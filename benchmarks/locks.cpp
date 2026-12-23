// Controlled experiment only. Independent stores do not preserve global LRU or
// MSET.
#include "database.hpp"
#include <iostream>
#include <memory>
#include <thread>
using namespace std;
int main() {
  cout << "stores,pattern,run,ops_s\n";
  for (int count : {1, 8})
    for (bool hot : {false, true})
      for (int run = 0; run <= 3; run++) {
        vector<unique_ptr<Database>> stores;
        for (int i = 0; i < count; i++)
          stores.emplace_back(make_unique<Database>(Config{}));
        vector<thread> threads;
        atomic<int> ready{0};
        atomic<bool> start{false};
        for (int i = 0; i < 4; i++)
          threads.emplace_back([&, i] {
            Args cmd{"INCR", hot ? "0" : to_string(i)};
            ++ready;
            while (!start)
              this_thread::yield();
            for (int j = 0; j < 50000; j++) {
              auto &store = stores[(hot ? 0 : i) % count];
              if (store->run(cmd).front() != ':')
                abort();
            }
          });
        while (ready < 4)
          this_thread::yield();
        auto begin = chrono::steady_clock::now();
        start = true;
        for (auto &t : threads)
          t.join();
        double elapsed =
            chrono::duration<double>(chrono::steady_clock::now() - begin)
                .count();
        for (int i = 0; i < (hot ? 1 : 4); i++)
          if (stores[i % count]->run({"GET", to_string(i)}) !=
              bulk(hot ? "200000" : "50000"))
            return 1;
        if (run)
          cout << count << "," << (hot ? "hot" : "distinct") << "," << run
               << "," << int(200000 / elapsed) << "\n";
      }
}
