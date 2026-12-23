# RedisLite

A C++17 in-memory string database with a native TCP server, interactive client, RESP2 framing, bounded worker pool, exact LRU, indexed expiry and recoverable append-only storage.

**Why build this?** A counter increment takes a few lines of C++. Keeping the counter correct through simultaneous requests, eviction and process death makes the boundaries between algorithms, operating systems and databases visible. This project exposes those boundaries in a small codebase you can step through.

For trusted local experiments only. There is no authentication, encryption, replication or Redis data-file compatibility. The default is volatile storage on 127.0.0.1:6380.

## Start on Windows

Install Visual Studio 2022 with Desktop development with C++, its CMake tools and a Windows SDK. Python 3.10+ enables network tests, the demo, benchmarks and the optional Tk monitor. No package install is needed for the database. From the parent directory of your clone, run the commands below.

```powershell
Set-Location RedisLite
.\scripts\dev.ps1 build
.\scripts\dev.ps1 test
.\scripts\dev.ps1 demo
.\scripts\dev.ps1 server --workers 4 --aof periodic --dir data
# In a second PowerShell window at the project root
.\scripts\dev.ps1 client
```

The wrapper locates Visual Studio's bundled CMake when absent from PATH. With CMake 3.21+ on PATH, equivalent commands are `cmake --preset windows`, `cmake --build --preset windows` and `ctest --preset windows`. Binaries are in `build/Release`. For a modern MinGW-w64 with C++17 threads, use a separate build folder and `cmake -S . -B build-gcc -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release` followed by `cmake --build build-gcc`. That path is unverified.

## Start on Linux

Use GCC 9+ or a recent Clang, Make, pthreads and CMake 3.21+. The Linux path targets POSIX sockets and flock.

```bash
bash scripts/dev.sh build
bash scripts/dev.sh test
bash scripts/dev.sh demo
bash scripts/dev.sh server --keys 10000 --aof periodic
# In a second terminal
bash scripts/dev.sh client 127.0.0.1 6380
```

Direct commands are `cmake --preset linux`, `cmake --build --preset linux` and `ctest --preset linux`. Executables are in `build/`. The included benchmark results were collected on Windows.

## Try it

```text
PING
SET course "Civil engineering"
APPEND course " at IIT Bombay"
GET course
MSET visits 0 topic networks
INCR visits
EXPIRE topic 30
TTL topic
MGET visits topic missing
INFO
QUIT
```

QUIT ends one session. Ctrl+C stops the server. Restart with the same AOF settings to resume. Try `redis-cli -2 -h 127.0.0.1 -p 6380 GET course` if installed. See the [wire and command reference](docs/COMMAND_REFERENCE.md).

## Architecture

```mermaid
flowchart LR
 CLI[CLI or RESP2 peer] <--> R[WSAPoll or poll]
 R --> Q[Bounded FIFO]
 Q --> W[Worker pool]
 W --> P[Parse and serialize]
 P --> D[Database mutex]
 T[50 ms maintenance] --> D
 D --> H[Hash map]
 D --> L[LRU list]
 D --> X[Deadline tree]
 D --> J[Ordered journal]
 J --> F[(store.aof)]
 F -->|startup replay| H
```

One worker owns a connection at a time. Workers run nonblocking I/O and parse concurrently. One mutex serializes commands, expiry and log ordering. Writes plan evictions, append one batch and then change memory. REWRITEAOF pauses commands while replacing the log. [Engineering audit](docs/ENGINEERING_AUDIT.md) · [Architecture](docs/ARCHITECTURE.md) · [Concurrency](docs/CONCURRENCY.md) · [Persistence](docs/PERSISTENCE.md) · [Design decisions](docs/DESIGN_DECISIONS.md)

## Server options

Pass space-separated option/value pairs. Numeric options are positive integers.

| Flag | Default | Meaning |
|---|---|---|
| --host / --port | 127.0.0.1 / 6380 | IPv4 literal and TCP port |
| --workers | 4 | 1–128 worker threads |
| --clients / --queue | 1200 / 1024 | Active connections and waiting tasks, max 10000 / 100000 |
| --timeout | 30 | Idle seconds, max 86400 |
| --keys | 100000 | Live keys, max 1000000 |
| --bytes | 67108864 | Estimated data budget |
| --policy | lru | lru or noeviction |
| --aof / --dir | off / data | off, buffered, periodic or durable, plus trusted local directory |
| --log | info | error, info or debug structured stderr events |
| --stop-file | unset | Stop when this path exists, useful for test harnesses |

## Cost model

Let N be live keys, H allocated hash buckets, T expiring keys, K argument keys, B bytes processed, E victims and D due deadlines. Table costs are expected and amortized. Collisions may require N key comparisons per lookup. Tree terms count comparisons, which can each scan a common key prefix. Rehash can visit all elements and allocate another bucket array. Space excludes stored values, socket buffers and rehash.

| Operation | Expected time | Extra space |
|---|---|---|
| PING, QUIT, INFO, DBSIZE | O(1) for fixed counters | O(1) |
| GET, EXISTS, TTL | O(1 + B) | O(reply bytes) |
| MGET | O(K + B) | O(K + B) |
| LRU promotion or unlink | O(1) with iterator | O(1) |
| SET, DEL, APPEND, INCR, DECR | O(1 + B), add O(log(T+1)) per changed expiry | O(1 + B) |
| MSET | O(K + B), plus changed expiries | O(K + B) |
| EXPIRE, PERSIST | O(1 + B + log(T+1)) | O(B + 1) |
| FLUSHALL | O(1 + N + T + H) conservative including bucket reset | implementation-dependent tree teardown stack, buckets may remain allocated |
| REWRITEAOF | O(1 + N + B) | O(1 + largest row) RAM, O(N + B) disk |
| Eviction planning and removal | O(K + E + B) plus expiry updates | O(K + E + B) |
| Expiry sweep | O(1 + D log(T+1) + B) | O(largest key) |

Add the expiry sweep to every command and the eviction row to applicable writes. A failed capacity plan can examine the entire LRU. A frame of F bytes takes O(F) parsing time and space in one pass, with O(F²) total time possible across tiny fragments. Replay scans the log and pays index costs per historical change. Each poll pass scans all connected peers. Disk latency and waiting for the mutex are additional. The map, list and tree use O(H + N + T + stored bytes) space. INFO charges 96 + key bytes + value bytes per entry. This estimate excludes duplicate keys, tree nodes, buckets, spare capacity, allocator fragmentation, I/O buffers and stacks. Use process RSS for physical working-set observations.

## Measurements

Audited Windows 11 build, i7-12700H, MSVC 19.43 x64 Release. At 10 loopback clients with four workers and persistence off, median throughput across three runs was **28,972 GET/s**, **27,026 SET/s**, **29,691 ops/s at 80% reads** and **19,711 INCR/s**. Durable SET measured **334/s**. These numbers include a Python load generator on the same laptop. Four workers were slower than one for GET in this matrix.

![Throughput, tail latency and durability cost](results/audit/performance.png)

[Method and limitations](docs/BENCHMARKS.md) · [CSV](results/audit/runs.csv) · [JSON](results/audit/runs.json) · [Tests](docs/TESTING.md)

Run `.\scripts\dev.ps1 bench` to generate a fresh set in `results/latest/`. Optional psutil adds RSS and Matplotlib renders the chart. Run `.\scripts\dev.ps1 dashboard 6380` while the server runs. Tk shows 60 samples of INFO, including the monitor connection and its own polling traffic. Linux uses `bash scripts/dev.sh bench` or `bash scripts/dev.sh dashboard`.

## Limits and next experiments

The poll loop scans connections. Command work shares one mutex. Large expiry bursts, compaction and durable sync can stall unrelated queries. A fragmented large frame may be reparsed many times. Per-client limits still allow significant aggregate buffer growth. Clock rollback can extend TTL. Future experiments include a stateful incremental decoder, a global I/O budget, group commit and per-shard LRU with documented changes in semantics.


## Further reading

[Command reference](docs/COMMAND_REFERENCE.md) • [Testing](docs/TESTING.md) • [Design decisions](docs/DESIGN_DECISIONS.md) • [MIT license](LICENSE)
