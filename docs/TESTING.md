# Verification guide

Build with the wrapper and run `.\scripts\dev.ps1 test` or `bash scripts/dev.sh test`. Check that **six** tests appear. If only unit appears, install or select Python 3.10+ and rerun CMake. Inspect verbose logs for platform-specific skips. Use `ctest --test-dir build -C Release -V -R stress` to see the exact counter result. Keep Python assertions enabled.

| CTest | Evidence |
|---|---|
| unit | Direct database semantics, capacity rejection, duplicate MSET, TTL with no timer, integer boundaries, binary framing, malformed inputs, bounded queue, durable replay and a forced temp-file failure |
| benchmark_contract | Exact operation ratios, 100-key overlap and rejection of mismatched replies |
| audit | Thirteen regression cases including LRU differential checks, bad framing, stalled output, interrupted batches, linked staging files, restart, exclusive writer, concurrent rewrite and background expiry |
| integration | One worker, partial packets, pipeline, NUL and CRLF, dropped client, deadline update, deletion/recreation, LRU, actual compiled CLI, protocol error and clean stop |
| recovery | Kill after durable acknowledgements, expired downtime, deletion and eviction replay, stale temporary file, short header, short payload, rewrite, checksum refusal |
| stress | 100 TCP connections synchronized by barrier, ten batches of 100 INCR per client, exact 100000, mixed SET/EXPIRE/GET/DECR/DEL across 20 clients, eviction, periodic log and restart |

Temporary directories isolate tests. Server fixtures wait for an actual connection and create a watched file for graceful shutdown. A corruption case checks a nonzero exit, the AOF diagnostic and unchanged log bytes. The fixture requires intentional kill tests to opt in. Optimized Python exits before running assertion-based suites. Hard-link checks skip on filesystems or in environments denying link creation. Run the standalone case in a permitted temporary directory with `python tests/audit.py build/Release/server.exe Audit.test_compaction_does_not_truncate_linked_file`. TTL checks wait beyond one second so they can tolerate scheduling latency. The stress test exercises interleavings without proving race freedom. The stale temp test models interruption before replacement. It does not simulate power loss or torn filesystem metadata.

## Sanitizers

In a Visual Studio x64 developer shell with the ASan runtime DLL on PATH:

```powershell
cmake -S . -B asan -G "Visual Studio 17 2022" -A x64 "-DCMAKE_CXX_FLAGS=/EHsc /fsanitize=address /Z7" -DCMAKE_EXE_LINKER_FLAGS=/DEBUG
cmake --build asan --config Release
ctest --test-dir asan -C Release --output-on-failure
```

The original RelWithDebInfo attempt failed with MSVC C1902. The audit used embedded symbols and /DEBUG at link time. See the [audit](ENGINEERING_AUDIT.md) for the checked-iterator build and the optional psutil resource probe. For an independent Linux ThreadSanitizer run on a supported host:

```bash
cmake -S . -B build-tsan -DCMAKE_CXX_FLAGS="-O1 -g -fsanitize=thread -fno-omit-frame-pointer"
cmake --build build-tsan -j4
ctest --test-dir build-tsan --output-on-failure
```

ThreadSanitizer was unavailable in the Windows toolchain. The Linux command is provided for future verification.
