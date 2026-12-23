#include "database.hpp"
#include <algorithm>
#include <limits>
#include <sstream>
#include <unordered_set>
using namespace std;
using namespace chrono;
namespace {
Number nowMs() {
  auto t = duration_cast<milliseconds>(system_clock::now().time_since_epoch())
               .count();
  return max<Number>(0, t);
}
Number cost(const string &k, const string &v) {
  return Number(k.size() + v.size()) + 96;
}
const string ok = "+OK\r\n", nil = "$-1\r\n", oom = "-ERR memory limit\r\n";
} // namespace
Database::Database(Config config)
    : cfg(move(config)), journal(cfg.dir, cfg.mode) {
  // Results are absolute images. A past deadline must also erase any
  // older value for that key, even if this image is never served.
  const auto cutoff = nowMs();
  journal.replay([&](const Batch &b) {
    apply(b);
    expire(cutoff);
  });
  expire(nowMs());
  replayExpired = expired;
  expired = 0;
  if (Number(rows.size()) > cfg.keys || bytes > cfg.bytes)
    throw runtime_error("increase limits to recover stored data");
}
void Database::erase(const string &k) {
  auto it = rows.find(k);
  if (it == rows.end())
    return;
  auto &e = it->second;
  bytes -= cost(k, e.value);
  if (e.deadline)
    deadlines.erase({e.deadline, k});
  recent.erase(e.link);
  rows.erase(it);
}
void Database::apply(const Batch &changes) {
  for (auto &c : changes) {
    if (c.deadline == -2) {
      recent.clear();
      rows.clear();
      deadlines.clear();
      bytes = 0;
      continue;
    }
    erase(c.key);
    if (c.deadline < 0)
      continue;
    recent.push_front(c.key);
    rows.emplace(c.key, Entry{c.value, c.deadline, recent.begin()});
    if (c.deadline)
      deadlines.emplace(c.deadline, c.key);
    bytes += cost(c.key, c.value);
  }
}
void Database::expire(Number now) {
  while (!deadlines.empty() && deadlines.begin()->first <= now) {
    auto key = deadlines.begin()->second;
    erase(key);
    ++expired;
  }
}
// Plan the entire transaction before logging. Never select a write target as a
// victim.
string Database::commit(Batch b, string reply) {
  Number size = bytes, count = Number(rows.size()), victims = 0;
  unordered_set<string> targets;
  for (auto &c : b) {
    if (c.deadline < 0)
      continue;
    if (c.value.size() > maxFrame)
      return "-ERR value too large\r\n";
    targets.insert(c.key);
    size += cost(c.key, c.value);
    auto old = rows.find(c.key);
    if (old == rows.end())
      ++count;
    else
      size -= cost(c.key, old->second.value);
  }
  auto it = recent.rbegin();
  while (size > cfg.bytes || count > cfg.keys) {
    if (cfg.policy != "lru" || it == recent.rend())
      return oom;
    auto &key = *it++;
    if (targets.count(key))
      continue;
    size -= cost(key, rows.at(key).value);
    --count;
    ++victims;
    b.push_back({key, "", -1});
  }
  journal.append(b);
  apply(b);
  evicted += victims;
  return reply;
}
string Database::execute(const Args &a, Number now) {
  if (a.empty())
    throw invalid_argument("empty command");
  string cmd = commandName(a[0]);
  auto require = [&](bool valid) {
    if (!valid)
      throw invalid_argument("wrong argument count");
  };
  auto n = a.size();
  if (cmd == "MGET")
    require(n >= 2);
  else if (cmd == "MSET")
    require(n >= 3 && n % 2);
  else if (cmd == "PING" || cmd == "QUIT" || cmd == "INFO" || cmd == "DBSIZE" ||
           cmd == "FLUSHALL" || cmd == "REWRITEAOF")
    require(n == 1);
  else if (cmd == "SET" || cmd == "APPEND" || cmd == "EXPIRE")
    require(n == 3);
  else if (cmd == "GET" || cmd == "DEL" || cmd == "EXISTS" || cmd == "TTL" ||
           cmd == "PERSIST" || cmd == "INCR" || cmd == "DECR")
    require(n == 2);
  else
    throw invalid_argument("unknown command");
  if (cmd == "PING")
    return "+PONG\r\n";
  if (cmd == "QUIT")
    return ok;
  if (cmd == "INFO")
    return bulk(info());
  if (cmd == "DBSIZE")
    return integer(Number(rows.size()));
  if (cmd == "FLUSHALL")
    return commit({{"", "", -2}}, ok);
  if (cmd == "REWRITEAOF") {
    if (cfg.mode == "off")
      return "-ERR persistence disabled\r\n";
    journal.rewrite([&](auto emit) {
      for (auto it = recent.rbegin(); it != recent.rend(); ++it) {
        auto &e = rows.at(*it);
        emit(Change{*it, e.value, e.deadline});
      }
    });
    return ok;
  }
  if (cmd == "MSET" || cmd == "SET") {
    Batch b;
    unordered_set<string> seen;
    for (size_t i = n - 2; i > 0;) {
      if (seen.insert(a[i]).second)
        b.push_back({a[i], a[i + 1]});
      if (i == 1)
        break;
      i -= 2;
    }
    reverse(b.begin(), b.end());
    return commit(move(b), ok);
  }
  if (cmd == "GET") {
    auto it = rows.find(a[1]);
    if (it == rows.end()) {
      ++misses;
      return nil;
    }
    ++hits;
    recent.splice(recent.begin(), recent, it->second.link);
    return bulk(it->second.value);
  }
  if (cmd == "MGET") {
    // A size error must not promote a prefix of this request.
    vector<List::iterator> promote;
    promote.reserve(n - 1);
    string result = "*" + to_string(n - 1) + "\r\n";
    for (size_t i = 1; i < n; ++i) {
      auto it = rows.find(a[i]);
      if (it == rows.end()) {
        result += nil;
      } else {
        promote.push_back(it->second.link);
        result += bulk(it->second.value);
      }
      if (result.size() > 8 * maxFrame)
        return "-ERR reply too large\r\n";
    }
    for (auto link : promote)
      recent.splice(recent.begin(), recent, link);
    hits += promote.size();
    misses += n - 1 - promote.size();
    return result;
  }
  auto &k = a[1];
  auto it = rows.find(k);
  bool exists = it != rows.end();
  auto deadline = exists ? it->second.deadline : 0;
  if (cmd == "EXISTS")
    return integer(exists);
  if (cmd == "TTL")
    return integer(!exists ? -2 : deadline ? (deadline - now) / 1000 : -1);
  if (cmd == "DEL")
    return exists ? commit({{k, "", -1}}, integer(1)) : integer(0);
  if (cmd == "PERSIST")
    return deadline ? commit({{k, it->second.value}}, integer(1)) : integer(0);
  if (cmd == "EXPIRE") {
    auto seconds = number(a[2]);
    if (seconds > (numeric_limits<Number>::max() - now) / 1000)
      throw invalid_argument("deadline overflow");
    if (!exists)
      return integer(0);
    if (seconds <= 0)
      return commit({{k, "", -1}}, integer(1));
    return commit({{k, it->second.value, now + seconds * 1000}}, integer(1));
  }
  string v = exists ? it->second.value : "";
  if (cmd == "APPEND") {
    v += a[2];
    return commit({{k, v, deadline}}, integer(Number(v.size())));
  }
  auto x = exists ? number(v) : 0;
  bool inc = cmd == "INCR";
  if (x ==
      (inc ? numeric_limits<Number>::max() : numeric_limits<Number>::min()))
    throw invalid_argument("integer overflow");
  x += inc ? 1 : -1;
  return commit({{k, to_string(x), deadline}}, integer(x));
}
string Database::run(const Args &args) {
  auto begin = steady_clock::now();
  lock_guard<mutex> guard(gate);
  if (failed)
    return "-ERR storage unavailable\r\n";
  string reply;
  try {
    auto now = nowMs();
    expire(now);
    reply = execute(args, now);
  } catch (const invalid_argument &e) {
    reply = string("-ERR ") + e.what() + "\r\n";
  } catch (...) {
    failed = true;
    return "-ERR storage failure\r\n";
  }
  ++commands;
  nanos += duration<double, nano>(steady_clock::now() - begin).count();
  return reply;
}
void Database::maintain(bool flush, bool closing) {
  lock_guard<mutex> guard(gate);
  if (failed)
    return;
  try {
    auto previous = expired;
    expire(nowMs());
    if (!closing)
      activeExpired += expired - previous;
    if (closing)
      journal.flush(true);
    else if (flush && cfg.mode == "periodic") {
      journal.flush(false);
      ++periodicFlushes;
    }
  } catch (...) {
    failed = true;
  }
}
string Database::info() const {
  double up = duration<double>(steady_clock::now() - start).count();
  ostringstream o;
  o.precision(15);
  auto metric = [&](const char *k, auto v) { o << k << ":" << v << "\r\n"; };
  metric("uptime_seconds", up);
  metric("keys", rows.size());
  metric("clients", clients.load());
  metric("commands", commands);
  metric("commands_per_second", commands / max(0.001, up));
  metric("hits", hits);
  metric("misses", misses);
  metric("hit_ratio", double(hits) / max(1.0, double(hits) + double(misses)));
  metric("evictions", evicted);
  metric("expired", expired);
  metric("active_expired", activeExpired);
  metric("replay_expired", replayExpired);
  metric("periodic_flushes", periodicFlushes);
  metric("estimated_bytes", bytes);
  metric("workers", cfg.workers);
  metric("persistence", cfg.mode);
  metric("avg_us", nanos / 1000 / max<uint64_t>(1, commands));
  return o.str();
}
