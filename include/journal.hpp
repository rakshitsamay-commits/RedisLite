#pragma once
#include "protocol.hpp"
#include <cstdio>
#include <functional>
struct Change {
  std::string key, value;
  Number deadline = 0;
}; // -1 deletes, -2 clears
using Batch = std::vector<Change>;
class Journal {
  intptr_t lockId = 0;
  std::string path, mode;
  FILE *file = nullptr;
  void openAppend();

public:
  Journal(std::string dir, std::string policy);
  ~Journal();
  Journal(const Journal &) = delete;
  Journal &operator=(const Journal &) = delete;
  void replay(const std::function<void(const Batch &)> &);
  void append(const Batch &);
  void flush(bool durable);
  void
  rewrite(const std::function<void(const std::function<void(Change)> &)> &);
};
