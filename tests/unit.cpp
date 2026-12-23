#include "database.hpp"
#include "pool.hpp"
#include <filesystem>
#include <future>
#include <iostream>
using namespace std;
#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x))                                                                  \
      throw runtime_error("check failed: " #x);                                \
  } while (false)
int main() {
  Config c;
  c.keys = 2;
  Database d(c);
  auto test = [&](Args a, string expected) {
    auto actual = d.run(a);
    CHECK(actual == expected);
  };
  auto error = [&](Args a) { CHECK(d.run(a)[0] == '-'); };
  test({"ping"}, "+PONG\r\n");
  test({"quit"}, "+OK\r\n");
  CHECK(d.run({"info"}).find("workers:4") != string::npos);
  error({});
  error({"bad"});
  error({"set", "x"});
  error({"MSET", "x", "1", "y"});
  test({"MSET", "a", "1", "b", "2"}, "+OK\r\n");
  test({"MGET", "b", "z", "a"}, "*3\r\n$1\r\n2\r\n$-1\r\n$1\r\n1\r\n");
  test({"INCR", "a"}, integer(2));
  test({"DECR", "a"}, integer(1));
  test({"APPEND", "a", " "}, integer(2));
  error({"INCR", "a"});
  test({"SET", "c", "3"}, "+OK\r\n");
  test({"EXISTS", "b"}, integer(0));
  test({"GET", "a"}, bulk("1 "));
  test({"DBSIZE"}, integer(2));
  test({"EXPIRE", "a", "10"}, integer(1));
  CHECK(d.run({"TTL", "a"}) != ":-1\r\n");
  test({"PERSIST", "a"}, integer(1));
  test({"TTL", "a"}, integer(-1));
  test({"EXPIRE", "a", "0"}, integer(1));
  test({"TTL", "a"}, integer(-2));
  test({"DEL", "c"}, integer(1));
  test({"DEL", "c"}, integer(0));
  for (auto v : {"9223372036854775807", "-9223372036854775808"}) {
    test({"SET", "x", v}, "+OK\r\n");
    error({*v == '-' ? "DECR" : "INCR", "x"});
    test({"GET", "x"}, bulk(v));
  }
  error({"EXPIRE", "x", "9223372036854775807"});
  test({"FLUSHALL"}, "+OK\r\n");
  test({"DBSIZE"}, integer(0));
  c.bytes = 98;
  c.policy = "noeviction";
  Database small(c);
  CHECK(small.run({"SET", "a", "b"})[0] == '+');
  CHECK(small.run({"APPEND", "a", "x"})[0] == '-');
  CHECK(small.run({"GET", "a"}) == bulk("b"));
  Args a = {"SET", "", string("x\r\n\0", 4)}, b;
  auto f = request(a);
  for (size_t i = 0; i < f.size(); i++)
    CHECK(!parse(f.substr(0, i), b));
  CHECK(parse(f + f, b) == f.size() && a == b);
  for (auto s : {"\r\n", "*0\r\n", "*1\r\n$-1\r\n", "*1\r\n$1\r\nx!!"}) {
    bool bad = false;
    try {
      parse(s, b);
    } catch (invalid_argument &) {
      bad = true;
    }
    CHECK(bad);
  }
  // Exactly the encoded frame cap remains legal, including the final CRLF.
  auto maximum = request({string(maxFrame - 16, 'a')});
  CHECK(maximum.size() == maxFrame);
  CHECK(parse(maximum, b) == maxFrame);
  string out;
  CHECK(response(bulk(a[2]), out) && out == a[2]);
  c.dir = "unit-" +
          to_string(chrono::steady_clock::now().time_since_epoch().count());
  c.mode = "durable";
  {
    Database disk(c);
    CHECK(disk.run({"SET", "a", "b"})[0] == '+');
  }
  {
    Database disk(c);
    CHECK(disk.run({"GET", "a"}) == bulk("b"));
  }
  // Hold the only worker so the next job fills the queue deterministically.
  promise<void> running, release;
  auto wait = release.get_future();
  Pool pool(1, 1);
  CHECK(pool.submit([&] {
    running.set_value();
    wait.wait();
  }));
  running.get_future().wait();
  // Unblock the worker even if an assertion about submission would fail.
  bool accepted = pool.submit([] {});
  bool overflow = pool.submit([] {});
  release.set_value();
  pool.stop();
  CHECK(accepted && !overflow);
  CHECK(!pool.submit([] {}));
  CHECK(small.run({"MSET", "a", "x", "b", "y"})[0] == '-');
  CHECK(small.run({"GET", "a"}) == bulk("b"));
  Config limited;
  limited.bytes = 196;
  Database two(limited);
  CHECK(two.run({"MSET", "a", "1", "b", "2", "a", "3"})[0] == '+');
  CHECK(two.run({"GET", "a"}) == bulk("3"));
  CHECK(two.run({"SET", "c", "42"})[0] == '+');
  CHECK(two.run({"DBSIZE"}) == integer(1));
  CHECK(two.run({"EXPIRE", "c", "1"}) == integer(1));
  this_thread::sleep_for(chrono::milliseconds(1100));
  CHECK(two.run({"GET", "c"}) == "$-1\r\n");
  // A directory at the staging path forces a real rewrite I/O error.
  filesystem::create_directory(c.dir + "/store.aof.tmp");
  {
    Database disk(c);
    CHECK(disk.run({"REWRITEAOF"})[0] == '-');
    CHECK(disk.failed);
  }
  {
    Database disk(c);
    CHECK(disk.run({"GET", "a"}) == bulk("b"));
  }
  filesystem::remove_all(c.dir);
  cout << "unit checks passed\n";
}
