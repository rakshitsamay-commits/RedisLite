#pragma once
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>
class Pool {
  std::mutex mutex;
  std::condition_variable ready;
  std::deque<std::function<void()>> jobs;
  std::vector<std::thread> threads;
  size_t limit;
  bool stopping = false;
  void work() {
    for (;;) {
      std::unique_lock<std::mutex> lock(mutex);
      ready.wait(lock, [&] { return stopping || !jobs.empty(); });
      if (jobs.empty())
        return;
      auto job = std::move(jobs.front());
      jobs.pop_front();
      lock.unlock();
      job();
    }
  }

public:
  Pool(int count, size_t capacity) : limit(capacity) {
    try {
      while (count--)
        threads.emplace_back([this] { work(); });
    } catch (...) {
      stop();
      throw;
    }
  }
  bool submit(std::function<void()> job) {
    std::lock_guard<std::mutex> lock(mutex);
    if (jobs.size() >= limit || stopping)
      return false;
    jobs.push_back(std::move(job));
    ready.notify_one();
    return true;
  }
  void stop() {
    {
      std::lock_guard<std::mutex> lock(mutex);
      stopping = true;
    }
    ready.notify_all();
    for (auto &t : threads)
      if (t.joinable())
        t.join();
  }
  ~Pool() { stop(); }
};
