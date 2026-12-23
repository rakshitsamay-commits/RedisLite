# Reproducible performance notes

Windows 11 build 26300, Intel Core i7-12700H, 20 logical processors, 16,962,281,472 bytes reported RAM. MSVC 19.43.34810 x64 Release, Visual Studio 2022 CMake 3.30.5, Python 3.13.7. No sanitizer in timed binaries. redis-server and redis-cli were absent from PATH. No external Redis comparison was performed.

## Audit run · methodology 2

Run `.\scripts\dev.ps1 bench` or `bash scripts/dev.sh bench` after building. Output goes to results/latest. The original measurements and [audit CSV](../results/audit/runs.csv), [JSON](../results/audit/runs.json), [environment](../results/audit/environment.json) and graph remain intact. The C++ lock experiment runs separately after the TCP benchmark. Optional psutil samples the server's RSS and Matplotlib renders the plots.

The audit ran 225 measured trials totaling 1,258,000 requests. One Python asyncio event loop on the server laptop drives preconnected TCP sessions over IPv4 loopback, with at most one request outstanding per session. Configurations run in fixed order with fresh server processes for one and four workers with AOF off, then buffered, periodic and durable with four workers. The harness uses a temporary directory, a stop file, --queue 2048, --timeout 300 and a separate control connection. Checking for the stop file is part of the reactor's work. Sessions accumulate across client counts. Connection setup and the 100-key preload are outside timing.

The mixed schedules now read and write the same 100 preloaded keys. For client i, request j and C clients, ordinal = j*C+i, key = (37*ordinal+floor(ordinal/100)) modulo 100. Read when (i+j) modulo 10 is below the target number of reads per ten. Values are 32 repeated bytes. Hot GET uses key zero. INCR shares one counter, reset before each timed trial. A run validates each response type, read payloads, command counts, expected hit counts and the final INCR value. All reads in this matrix should hit. It measures a small resident set without eviction pressure. Repeated identical SET values do not test read-after-write visibility.

Except for the persistence comparison, each client sends R = max(10, 10*ceil(300/C)) operations per measured run. At 500 and 1,000 clients this is only ten operations each. Warm-up is max(10, floor(R/5)) per client before three runs. For SET at ten clients and four workers across all policies, R = 100 and the driver repeats complete 1,000-operation blocks until elapsed time reaches at least 1.25 s. Each periodic trial must span a maintenance flush as counted between INFO samples. The counter is evidence of a successful fflush call. It cannot establish that dirty bytes reached stable storage.

Throughput covers scheduling the sessions to completing and validating the last reply. Each request's latency covers writer.write through response validation. Sorting and summary computation are outside that timer. Metrics below are medians across three runs of each per-run statistic. P95 and P99 use nearest rank. At ten clients with four workers, AOF off, GET median post-run RSS was 5,763,072 bytes.

| Workload | ops/s | mean µs | median µs | P95 µs | P99 µs |
|---|---:|---:|---:|---:|---:|
| GET | 28,972 | 328.94 | 261.8 | 723.6 | 1,070.6 |
| SET | 27,026 | 343.64 | 282.3 | 696.9 | 876.0 |
| 80% GET | 29,691 | 315.81 | 273.35 | 678.9 | 1,165.0 |
| 50% GET | 23,778 | 401.88 | 305.1 | 758.7 | 1,064.2 |
| Hot GET | 21,593 | 443.39 | 414.85 | 763.4 | 875.0 |
| INCR | 19,711 | 470.26 | 412.85 | 837.9 | 973.8 |

At ten clients and four workers, SET measured 27,026 ops/s off, 22,625 buffered, 25,716 periodic and 334 durable. All three periodic trials recorded one flush. Comparing SET across workers at ten clients involves different trial lengths.

| GET clients | 1 worker ops/s | 4 workers ops/s |
|---:|---:|---:|
| 1 | 11,320 | 8,788 |
| 10 | 30,124 | 28,972 |
| 50 | 34,858 | 21,814 |
| 100 | 38,440 | 19,416 |
| 500 | 25,407 | 17,874 |
| 1,000 | 23,388 | 19,995 |

![Audit matrix](../results/audit/performance.png)

One worker measured higher GET rates at every tested client count. The benchmark does not isolate changes in contention, wake frequency, generator overhead, scheduling or machine load. The revised driver changes the mix and validates more work. Do not attribute a difference from historical numbers to a specific code change. The load is closed-loop and cannot represent fixed-rate arrivals during stalls. A separate [in-process repeat](../results/audit/locks.csv) measured 1,721,081 versus 4,866,630 distinct-key INCR/s on one versus eight independent stores. Only four stores were active. This excludes socket traffic and cross-store coordination.

## Historical matrices

The following sections describe the **original**, pre-audit driver only. [Original CSV](../results/runs.csv) and [JSON](../results/runs.json) remain available. The original mixed selection permanently separated keys used for reads from those used for writes. It accepted some incorrect response types and did not verify a timed periodic flush. Do not use these numbers as current-server claims.

For each client count, preconnected clients repeat a deterministic stride through 100 preloaded keys with 32-byte values. Hot GET concentrates on key 0 and INCR shares a separate counter. Mixes assign reads by index modulo 10. Each client runs R = max(3, ceil(1000 / clients)) operations per trial. Warm-up is max(1, floor(R/5)) requests per client before three timed runs. Thus 500 and 1000 clients issue 1500 and 3000 requests per run. Timings include asyncio scheduling and reply validation. P95 and P99 are nearest-rank per run. Median and mean use Python statistics. Tables take each metric's median across the three runs. RSS is a post-run process sample. INFO estimates only charged data. Read probes hit preloaded keys, giving 100% hit rate by design. Write-only hit ratio is null.

### Original four workers, ten clients, persistence off

| Workload | ops/s | mean µs | median µs | P95 µs | P99 µs |
|---|---:|---:|---:|---:|---:|
| GET | 32505 | 295.42 | 270.95 | 349.50 | 553.00 |
| SET | 34098 | 282.15 | 281.30 | 369.70 | 424.80 |
| 80% GET | 36434 | 264.66 | 257.05 | 345.80 | 404.40 |
| 50% GET | 33856 | 283.98 | 277.05 | 369.40 | 451.10 |
| Hot GET | 35071 | 275.94 | 267.55 | 356.80 | 501.40 |
| INCR | 35049 | 274.55 | 274.10 | 333.40 | 368.80 |

Median GET RSS here was 5,771,264 bytes. Median SET ops/s at the same concurrency measured 34,098 off, 31,217 buffered, 35,882 periodic and 336 durable. Short periodic runs can complete before any periodic flush. Differences between the first three are noisy. Per-command durable sync strongly reduced throughput on this machine.

| GET clients | 1 worker ops/s | 4 workers ops/s |
|---:|---:|---:|
| 1 | 15595 | 14307 |
| 10 | 32493 | 32505 |
| 50 | 35405 | 34769 |
| 100 | 35897 | 35309 |
| 500 | 31143 | 29342 |
| 1000 | 28819 | 28900 |

![Run comparison](../results/performance.png)

The single Python process, loopback, short runs, fixed test order, scheduler, disk and shared laptop load limit generalization. Closed-loop tests reduce offered load when the server slows. They cannot predict tails under a fixed arrival rate. No profiling isolates the bottleneck. Compare longer runs with independent generators before claiming linear scalability.

### Original synchronization experiment

[locks.cpp](../benchmarks/locks.cpp) bypasses sockets. Four threads each execute 50,000 INCRs after a start flag. It checks the result, discards a warm-up and records three runs in [locks.csv](../results/locks.csv). Median distinct-key rates were 1,713,757 ops/s in one Database and 7,108,280 with eight independent stores, four active. Hot-key rates were 1,775,658 and 2,065,027. All hot operations still take one mutex. Variation there illustrates scheduling noise. This is a partitioning experiment without global eviction, shared AOF or cross-store atomicity. It motivates further profiling without establishing a drop-in improvement for the server.

### Clean-build repeat

The tables above describe the first measurement set. After a small cleanup including shared command normalization and using unordered_set for target membership, the clean Release build ran the entire matrix again. [Verification CSV](../results/verification/runs.csv), [JSON](../results/verification/runs.json) and [chart](../results/verification/performance.png) preserve this second set independently. At ten clients, four workers, AOF off, median GET was 35,932 ops/s with median run P99 426.6 µs. SET reached 37,209 ops/s, 80% reads 35,600, 50% reads 34,586, hot GET 35,779 and INCR 35,695. Durable SET was 338 ops/s. GET at 100 clients measured 35,006 with one worker and 34,788 with four. At 1,000 clients it measured 30,906 and 27,861 respectively. These repeat measurements show variability and do not isolate a causal effect from code changes.
