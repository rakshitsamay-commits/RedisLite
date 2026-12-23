#include "database.hpp"
#include "net.hpp"
#include "pool.hpp"
#include <cerrno>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <memory>
using namespace std;
using namespace chrono;
namespace {
atomic<bool> quit{false};
static_assert(atomic<bool>::is_always_lock_free);
void signalStop(int) { quit.store(true); }
Config options(int argc, char **argv) {
  Config c;
  for (int i = 1; i < argc; i += 2) {
    if (i + 1 == argc)
      throw invalid_argument("missing option value");
    string k = argv[i], v = argv[i + 1];
    auto limit = [&](Number max) {
      auto n = number(v);
      if (n < 1 || n > max)
        throw invalid_argument("option out of range");
      return int(n);
    };
    if (k == "--stop-file")
      c.stopFile = v;
    else if (k == "--host")
      c.host = v;
    else if (k == "--port")
      c.port = limit(65535);
    else if (k == "--workers")
      c.workers = limit(128);
    else if (k == "--queue")
      c.queue = limit(100000);
    else if (k == "--clients")
      c.clients = limit(10000);
    else if (k == "--timeout")
      c.timeout = limit(86400);
    else if (k == "--keys")
      c.keys = limit(1000000);
    else if (k == "--bytes") {
      c.bytes = number(v);
      if (c.bytes < 1)
        throw invalid_argument("invalid bytes");
    } else if (k == "--dir" && !v.empty())
      c.dir = v;
    else if (k == "--policy" && (v == "lru" || v == "noeviction"))
      c.policy = v;
    else if (k == "--log" && (v == "info" || v == "error" || v == "debug"))
      c.log = v;
    else if (k == "--aof" && (v == "off" || v == "buffered" ||
                              v == "periodic" || v == "durable"))
      c.mode = v;
    else
      throw invalid_argument("invalid option or choice");
  }
  return c;
}
struct Peer {
  Socket socket;
  string input, output;
  size_t sent = 0;
  bool closing = false, dead = false, buffered = false;
  atomic<bool> busy{false};
  steady_clock::time_point last = steady_clock::now();
  explicit Peer(Socket peer) : socket(std::move(peer)) {}
  void service(Database &db) {
    auto fd = socket.fd;
    if (output.empty()) {
      if (!buffered) {
        char buf[16384];
        auto n = recv(fd, buf, sizeof buf, 0);
        if (n <= 0) {
          dead = n == 0 || !retryable();
          return;
        }
        input.append(buf, size_t(n));
        last = steady_clock::now();
      }
      buffered = false;
      size_t used = 0;
      try {
        for (int i = 0; i < 64 && used < input.size() && output.size() < 65536;
             i++) {
          Args a;
          auto n = parse(string_view(input).substr(used), a);
          if (!n)
            break;
          used += n;
          output += db.run(a);
          if (a.size() == 1 && commandName(a[0]) == "QUIT") {
            closing = true;
            break;
          }
          buffered = i == 63 || output.size() >= 65536;
        }
      } catch (const invalid_argument &) {
        output += "-ERR protocol\r\n";
        closing = true;
      }
      input.erase(0, used);
      buffered = buffered && !input.empty();
    }
    if (!output.empty()) {
      auto n = send(fd, output.data() + sent, int(output.size() - sent), 0);
      if (n <= 0) {
        dead = n == 0 || !retryable();
        return;
      }
      sent += n;
      last = steady_clock::now();
      if (sent == output.size()) {
        string{}.swap(output);
        sent = 0;
        dead = closing;
      }
    }
  }
};
struct Server {
  Config cfg;
  Database db;
  mutex wakeMutex;
  condition_variable wake;
  // A generation change wakes polling on the first completed job.
  uint64_t completions = 0;
  Pool pool;
  explicit Server(Config c) : cfg(c), db(c), pool(c.workers, c.queue) {}
  void dispatch(shared_ptr<Peer> p) {
    // The reactor skips busy peers. Publish all buffer changes before clearing
    // busy.
    p->busy = true;
    if (!pool.submit([this, p] {
          try {
            p->service(db);
          } catch (...) {
            p->dead = true;
          }
          {
            lock_guard<mutex> guard(wakeMutex);
            p->busy = false;
            ++completions;
          }
          wake.notify_one();
        })) {
      p->busy = false;
      p->dead = true;
      if (cfg.log == "debug")
        cerr << "level=debug event=overload\n";
    }
  }
  void loop(Handle listener) {
    list<shared_ptr<Peer>> peers;
    while (!quit && !db.failed) {
      if (!cfg.stopFile.empty() && filesystem::exists(cfg.stopFile))
        break;
      uint64_t observed;
      {
        lock_guard<mutex> guard(wakeMutex);
        observed = completions;
      }
      vector<pollfd> fds{{listener, POLLIN, 0}};
      vector<shared_ptr<Peer>> idle;
      for (auto i = peers.begin(); i != peers.end();) {
        auto p = *i;
        if (!p->busy) {
          if (p->dead || steady_clock::now() - p->last > seconds(cfg.timeout)) {
            i = peers.erase(i);
            --db.clients;
            continue;
          }
          if (p->buffered && p->output.empty())
            dispatch(p);
          else {
            idle.push_back(p);
            fds.push_back(
                {p->socket.fd, short(p->output.empty() ? POLLIN : POLLOUT), 0});
          }
        }
        ++i;
      }
      // A task may finish between the busy check and poll. Never sleep long
      // with omitted peers.
      int timeout = idle.size() == peers.size() ? 25 : 0;
#ifdef _WIN32
      int count = WSAPoll(fds.data(), ULONG(fds.size()), timeout);
#else
      int count = poll(fds.data(), fds.size(), timeout);
      if (count < 0 && errno == EINTR)
        continue;
#endif
      if (count < 0)
        throw runtime_error("poll failure");
      if (!count && !timeout) {
        unique_lock<mutex> lock(wakeMutex);
        wake.wait_for(lock, milliseconds(1),
                      [&] { return completions != observed; });
      }
      for (size_t j = 0; j < idle.size(); j++)
        if (fds[j + 1].revents)
          dispatch(idle[j]);
      if (fds.front().revents & POLLIN)
        for (int j = 0; j < 64; j++) {
          Socket accepted(accept(listener, nullptr, nullptr));
          if (accepted.fd == invalid) {
            if (!retryable()) {
              // Descriptor exhaustion can keep the listener continuously
              // readable.
              cerr << "level=error event=accept_failed\n";
              this_thread::sleep_for(milliseconds(10));
            }
            break;
          }
          if (db.clients >= cfg.clients || !accepted.setup(true))
            continue;
          peers.push_back(make_shared<Peer>(std::move(accepted)));
          ++db.clients;
          if (cfg.log == "debug")
            cerr << "level=debug event=accepted clients=" << db.clients.load()
                 << endl;
        }
    }
  }
  void serve() {
    Socket listener(socket(AF_INET, SOCK_STREAM, 0));
    auto addr = address(cfg.host, cfg.port);
#ifndef _WIN32
    int one = 1;
    setsockopt(listener.fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#endif
    if (!listener.setup(true) ||
        ::bind(listener.fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) ||
        listen(listener.fd, SOMAXCONN))
      throw runtime_error("listen failure");
    if (cfg.log != "error")
      cerr << "level=info event=ready port=" << cfg.port
           << " workers=" << cfg.workers << endl;
    thread timer([&] {
      unsigned tick = 0;
      while (!quit && !db.failed) {
        this_thread::sleep_for(milliseconds(50));
        db.maintain(++tick % 20 == 0);
      }
    });
    try {
      loop(listener.fd);
    } catch (...) {
      quit = true;
      timer.join();
      pool.stop();
      db.maintain(false, true);
      throw;
    }
    quit = true;
    timer.join();
    pool.stop();
    db.maintain(false, true);
    if (db.failed)
      throw runtime_error("storage failure");
    if (cfg.log != "error")
      cerr << "level=info event=stopped\n";
  }
};
} // namespace
int main(int argc, char **argv) try {
  signal(SIGINT, signalStop);
  signal(SIGTERM, signalStop);
#ifdef _WIN32
  signal(SIGBREAK, signalStop);
#endif
  Network net;
  Server server(options(argc, argv));
  server.serve();
} catch (exception &e) {
  cerr << "level=error event=fatal reason=\"" << e.what() << "\"\n";
  return 1;
}
