#pragma once
#include "journal.hpp"
#include <atomic>
#include <chrono>
#include <list>
#include <mutex>
#include <set>
#include <unordered_map>
struct Config {
  std::string stopFile, host = "127.0.0.1", policy = "lru", mode = "off",
                        dir = "data", log = "info";
  int port = 6380, workers = 4, timeout = 30, clients = 1200, queue = 1024;
  Number keys = 100000, bytes = 67108864;
};
class Database {
  using List = std::list<std::string>;
  struct Entry {
    std::string value;
    Number deadline;
    List::iterator link;
  };
  Config cfg;
  Journal journal;
  List recent;
  std::unordered_map<std::string, Entry> rows;
  std::set<std::pair<Number, std::string>> deadlines;
  std::mutex gate;
  Number bytes = 0;
  std::uint64_t hits = 0, misses = 0, expired = 0, evicted = 0, commands = 0,
                activeExpired = 0, replayExpired = 0, periodicFlushes = 0;
  double nanos = 0;
  std::chrono::steady_clock::time_point start =
      std::chrono::steady_clock::now();
  void erase(const std::string &);
  void apply(const Batch &);
  void expire(Number);
  std::string commit(Batch, std::string);
  std::string execute(const Args &, Number);
  std::string info() const;

public:
  std::atomic<int> clients{0};
  std::atomic<bool> failed{false};
  explicit Database(Config);
  std::string run(const Args &);
  void maintain(bool flush = false, bool closing = false);
};
