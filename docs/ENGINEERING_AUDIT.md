# RedisLite engineering audit

17 December 2026 · Local Windows review · C++17, MSVC 19.43 x64, Visual Studio 2022, CMake 3.30.5, Python 3.13.7

**Verdict — suitable for controlled local demonstrations after the fixes. Production deployment remains out of scope.** Two high-impact persistence problems were reproduced. One could overwrite another file under a specific staging-file condition. The other stopped the server on a valid request with a large set of victims. Both now have regression coverage. No evidence from this review establishes general race freedom, leak freedom or power-loss durability.

## Scope and evidence

Reviewed the C++ engine, private AOF format, server, pool, native socket layer, CLI, RESP parser, tests, Python harness, benchmarks, dashboard collector, scripts, CMake presets and CI configuration. Cross-checked the documentation, learning material and stored results against execution paths. Fresh builds are separate from the pre-audit verify directory. All database experiments used disposable local data.

The [initial regression log](../results/audit/before.log) comes from the original verify/Release binary and the first twelve cases. It contains four assertion failures, two errors and one skipped hard-link case. One error was the absence of a proposed INFO metric, which did **not** establish a broken timer. The other was a receive timeout on an impossible frame. The link test was run separately before and after the fix with link creation permitted. The thirteenth case, for historical expiry versions, was added later. No baseline was fabricated for it.

## Confirmed failures, in order of impact

### High · Compaction could overwrite a linked file

**Location** — [src/journal.cpp](../src/journal.cpp), Journal::rewrite near line 185.

The old staging open used truncating mode on the reserved store.aof.tmp name. A hard link at this location pointed at a disposable backup. REWRITEAOF replaced its original seven bytes with an AOF payload. A stale alias to the live file would also invalidate the assumption that the original remains untouched until replacement. This requires an existing filesystem alias. An ordinary interrupted rewrite leaving a separate temp file does not by itself cause that situation.

The rewrite now checks the entry without following a symlink, refuses a directory or special file, detaches a stale regular file or link and creates the staging file exclusively. The directory is still assumed trusted. The independent [post-fix test](../results/audit/linked-file.log) verified the original backup bytes and recovered the rewritten row. The existing forced staging-directory failure case still passes. No real data was used.

### High · A valid write could stop the server

**Location** — [src/journal.cpp](../src/journal.cpp), record near line 61, and [src/database.cpp](../src/database.cpp), commit.

A small MSET can evict many very long keys under the key-count limit. Their tombstones can exceed the 128 MiB record limit even though the incoming request fits. With 130 long keys, a 170,000,000-byte budget and buffered persistence, the original code built the record and threw a generic storage error. The process exited with status 1. The revised serializer checks field capacity before extending the body. Format-limit rejection returns a command error before any bytes are written. Actual stream errors still stop service. Near the cap, the victims and serialized batch can still consume substantial temporary memory.

[Before](../results/audit/large-before.log) · [After](../results/audit/large-after.log) · [Opt-in regression](../tests/large_batch.py). The revised process answered subsequent commands, retained 130 entries and recovered the same count and sampled values after restart.

### Medium · Failed MGET changed the next eviction and INFO

**Location** — [src/database.cpp](../src/database.cpp), MGET branch near line 173.

With two keys, an oversized reply referencing the older key nine times and a missing key once returned an error yet added nine hits and one miss. The resulting promotion changed which row survived the next SET. This side effect was previously disclosed in the command reference. The contract is now stricter. MGET stages stable list iterators, then applies all promotions and counters in argument order only once the complete reply fits. The new test checks both statistics and the subsequent victim. Expiry at command entry and counting the failed command still occur.

### Medium · Framing accepted malformed or impossible lengths

**Location** — [src/protocol.cpp](../src/protocol.cpp), Reader::requestLength and parse.

Signed parsing converted a bulk length of -0 to zero. A declared payload equal to the entire request limit also caused the server to wait for data even though the frame could never fit. Both were reproduced over TCP. The parser now enforces unsigned lengths and checks consumed bytes, the declared payload, its terminator and the minimum possible remaining arguments. An encoded request exactly at the cap is accepted by a separate unit test. Counter arguments continue to support negative values.

### Medium · Test infrastructure could report success incorrectly

**Location** — [tests/system_test.py](../tests/system_test.py), server near line 61, [tests/unit.cpp](../tests/unit.cpp) and [tests/demo.py](../tests/demo.py).

The former fixture ignored a child that exited before teardown. A deliberately killed server in a normal fixture reproduced the omission. Unexpected exits now fail. Intentional crash cases opt in. Waiting, cleanup and reply framing checks no longer depend on Python assertions. Assertion-based scripts refuse optimized Python before running, verified with `python -O`. Recovery checks the expected AOF error and that corruption is preserved for inspection. The queue test releases its blocked worker before evaluating capacity assertions, avoiding a failure-path hang. The unit CTest now has a timeout.

### Low · CLI could connect on a mistyped port

**Location** — [client/main.cpp](../client/main.cpp), argument parsing near line 10.

The old stoi call accepted a numeric prefix with trailing text. A port ending in “oops” connected and completed PING. Full-string parsing and range checks now precede conversion. CLI request count and cumulative response-size limits are checked before sending or extending the buffer.

## Inspection findings and preventive changes

| Area | Assessment and change | Verification boundary |
|---|---|---|
| Worker completion | The old atomic pending predicate could miss a notification between checking and waiting. It also waited for all pending jobs. A timed wait bounded this delay. The reactor now snapshots a generation and workers publish a change under the same mutex used to wait. | Concurrent traffic and shutdown exercised. A missed wake was not isolated in a deterministic failing test. No deadlock was demonstrated. |
| Socket ownership | A raw accepted handle was unowned during allocation of Peer. A move-only Socket now takes ownership immediately. Repeated unexpected accept failures back off. | Churn test below. Allocation failure and OS descriptor exhaustion were not injected. |
| Expiration and replay | Deferring every expiry to EOF could retain a long history of dead rows. Replay now applies each batch and sweeps to a fixed startup cutoff, then sweeps current time at EOF. Later final images can recreate or persist a key. | New test checks six expired historical versions and surviving replacement and PERSIST values. Peak memory for arbitrary logs is not bounded by --bytes. |
| INFO and arithmetic | Signed cumulative latency could overflow after extensive concurrent waiting. Elapsed time accumulates as floating-point nanoseconds. Counters are unsigned. A pre-epoch clock reading is clamped before deadline arithmetic. Higher output precision helps long-running dashboard sampling. | Long-duration overflow was identified by inspection. No multi-year run or system-clock modification was attempted. |
| I/O errors | Journal writes and flushes also inspect the stream error flag. The Linux durable startup path syncs the containing directory. | Staging failure, corruption and truncation tested on Windows. No real disk-full or power-cut test. Linux path remains unexecuted. |
| Cost claims | Updated the README for amortized hash operations, rehash, retained buckets, key comparison costs, fragmentation, poll scans and additional expiry work. | Complexity review, not a hardware memory guarantee. |

INFO now separates session expirations, timer removals and historical versions in `expired`, `active_expired` and `replay_expired`. Consumers previously counting recovery in expired must update. `periodic_flushes` counts maintenance fflush calls. All four metrics are defined in the [command reference](COMMAND_REFERENCE.md).

## Concurrency and ownership analysis

- **Database gate.** Validation, read-modify-write, victim selection, journal append, application and reply construction run under one gate. Expiration and compaction take the same gate. An INCR cannot race another worker's DEL inside that transaction. Independent commands in a pipeline remain interleavable.
- **Lock order.** Pool::work releases the queue mutex before invoking a job. The reactor releases wakeMutex before submitting. Workers take wakeMutex after peer service returns. The timer is joined and work drains before final storage synchronization. No cyclic acquisition path was found in these paths. A blocked disk operation can stall unrelated requests and shutdown.
- **Peer lifetime.** The reactor dispatches only idle peers. A queued lambda owns a shared pointer. Publishing busy=false follows all mutable peer access by that worker. The list retains the peer until idle cleanup. Pool lifetime must remain shorter than that of the database and notification state.
- **Index lifetime.** The map stores list iterators. Same-list single-element splice preserves them, including duplicate MGET references. Victim names and due keys are copied before destructive steps. Deadline edits remove the old pair. The review found no surviving stale pair or invalid list iterator in tested paths.
- **Fault boundary.** Failed AOF operations stop service. A committed command whose response was lost is still ambiguous. Recovery trims only a short final fragment under the append-only assumption. Complete checksum failures stop startup. Restoring a writable state after arbitrary I/O errors is not promised.

## Verification results

| Build | CTest result | Elapsed | Detailed log |
|---|---:|---:|---|
| Fresh x64 Release | 6/6 | 16.11 s | [Release](../results/audit/build-audit.log) |
| Fresh MSVC Debug with checked iterators | 6/6 | 19.38 s | [Debug](../results/audit/build-checked.log) |
| Fresh Release AddressSanitizer with embedded symbols | 6/6 | 20.25 s | [ASan](../results/audit/build-audit-asan.log) |

Each sandboxed run skipped one nested hard-link case because Windows denied link creation. That case passed separately on rebuilt Release. No independent Debug or ASan hard-link result is claimed. The ordinary PowerShell build, demo and six-entry suite also passed. The demo recovered 11 and two missing values after killing its temporary child.

- [Audit regressions](../tests/audit.py) include a seeded 400-operation ordered-map reference model, byte accounting, protected MSET targets, active expiration, multi-packet output, pipeline boundaries and QUIT, exclusive writer locking, six cuts through an atomic eviction batch, second restart and concurrent MSET/MGET with ten rewrites and 300 increments. Concurrent scheduling remains nondeterministic.
- [Stress](../tests/system_test.py) verified 100 connected clients × 1,000 increments = 100,000 and a separate -2,000 decrement result. The mixed workload exercised churn, deletion, expiry and replay.
- [Process-resource probe](../results/audit/churn.json) used 600 sequential connections including 300 truncated requests and six rewrites. After draining to one control client the handle count was 77 at each sample. RSS rose from 5,787,648 to 5,816,320 bytes and was stable for the last three samples. This is limited evidence against per-connection leakage.
- [Clang-tidy 19.1.1](../results/audit/analyzer.log) analyzed eight translation units using selected core, C++, Unix, dead-code and use-after-move checks. No selected diagnostic pointed at project code. Two displayed warnings pointed inside MSVC filesystem headers. Four warnings were filtered by check selection. Static analysis and ASan do not detect all concurrency or lifetime defects.

## Benchmark review

The old driver permanently split read and write keys in mixed workloads, accepted some mismatched reply types and used short periodic trials that might not flush. Old results remain historical. The revised driver verifies command-specific responses, counts, hit probes and INCR totals. Every measured mixed schedule reads and writes all 100 keys. Two [benchmark contract tests](../tests/benchmark_test.py) cover that property and invalid replies.

The new matrix contains 225 trials and 1,258,000 timed operations. All three ten-client periodic SET trials recorded a flush between INFO samples. At ten clients and four workers, median GET was 28,972/s, SET 27,026/s and durable SET 334/s. At 100 clients GET measured 38,440/s with one worker and 19,416/s with four. **No end-to-end scaling benefit was established.** The independent-store experiment relaxes global semantics. The harness changed, so comparing old and new matrices cannot identify a code regression. See the [workload definitions and raw data](BENCHMARKS.md).

## Reproduction and open risks

Run in a Visual Studio x64 developer shell at the project root, with the ASan runtime on PATH. Use separate build directories. The optional resource probe needs psutil. The large-batch case uses substantial scratch resources and is intentionally outside routine CI.

```powershell
.\scripts\dev.ps1 build
.\scripts\dev.ps1 test -V
.\scripts\dev.ps1 demo
python tests/resource_probe.py build/Release/server.exe
python tests/large_batch.py build/Release/server.exe
cmake -S . -B build-checked -G "Visual Studio 17 2022" -A x64 -DCMAKE_POLICY_DEFAULT_CMP0141=NEW -DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded
cmake --build build-checked --config Debug -- /nr:false
ctest --test-dir build-checked -C Debug --output-on-failure
.\scripts\dev.ps1 bench
```

See [testing instructions](TESTING.md) for sanitizer builds. Priority follow-ups are a Linux ThreadSanitizer run, disk fault injection, a global socket-buffer budget, and profiling against an independent load generator. Linux, MinGW, hosted CI, GUI appearance and manual Ctrl+C behavior were not verified in this audit. The service assumes trusted clients and storage. It lacks authentication and encryption. The single gate, unbounded aggregate client memory relative to --bytes, repeated parsing of fragmented requests, volatile read recency, wall-clock rollback and absence of an exactly-once retry protocol remain important limits.
