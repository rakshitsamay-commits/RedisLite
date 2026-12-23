"""Closed-loop loopback test with one outstanding request per connection."""
import asyncio
import contextlib
import csv
import json
import math
from pathlib import Path
import platform
import statistics as stats
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests"))
from system_test import Client, frame, server

try:
    import psutil
except ImportError:
    psutil = None

VALUE = b"v" * 32
READS = {"get": 10, "set": 0, "mix80": 8, "mix50": 5, "hot": 10, "incr": 0}
COUNTS = (1, 10, 50, 100, 500, 1000)
GETS = [frame("GET", i) for i in range(100)]
SETS = [frame("SET", i, VALUE) for i in range(100)]
INCR = frame("INCR", "counter")


def schedule(name, clients, i, j):
    # Decouple key selection and operation. Every 10 requests per session
    # have the stated mix, and the measured matrix reads and writes all keys.
    if name == "incr":
        return INCR, "incr"
    ordinal = j * clients + i
    key = 0 if name == "hot" else (ordinal * 37 + ordinal // 100) % 100
    if (i + j) % 10 < READS[name]:
        return GETS[key], "get"
    return SETS[key], "set"


def rounds_for(count):
    return max(10, math.ceil(3000 / count / 10) * 10)


async def validate(reader, op):
    line = await reader.readline()
    if op == "get" and line == b"$32\r\n":
        if await reader.readexactly(34) == VALUE + b"\r\n":
            return
    elif op == "set" and line == b"+OK\r\n":
        return
    elif op == "incr" and line.startswith(b":") and line.endswith(b"\r\n"):
        if line[1:-2].isdigit() and int(line[1:-2]) > 0:
            return
    raise RuntimeError(f"invalid {op} reply {line!r}")


async def workload(conns, name, rounds, minimum=0):
    samples = []
    plans = [[schedule(name, len(conns), i, j) for j in range(rounds)]
             for i in range(len(conns))]

    async def session(plan, reader, writer):
        for packet, op in plan:
            start = time.perf_counter_ns()
            writer.write(packet)
            await writer.drain()
            await validate(reader, op)
            samples.append((time.perf_counter_ns() - start) / 1000)

    start = time.perf_counter()
    while True:
        await asyncio.gather(*(session(plan, *pair) for plan, pair in zip(plans, conns)))
        elapsed = time.perf_counter() - start
        if elapsed >= minimum:
            break
    samples.sort()

    def pct(p):
        return round(samples[math.ceil(p * len(samples)) - 1], 2)

    return dict(requests=len(samples), elapsed_s=round(elapsed, 6),
                ops_s=round(len(samples) / elapsed, 2),
                mean_us=round(stats.mean(samples), 2),
                median_us=round(stats.median(samples), 2),
                p95_us=pct(.95), p99_us=pct(.99))


async def measure(conns, name, admin, process, workers, mode):
    count = len(conns)
    persistence = count == 10 and workers == 4 and name == "set"
    rounds = 100 if persistence else rounds_for(count)
    await workload(conns, name, max(10, rounds // 5))
    rows = []
    for repeat in range(1, 4):
        if name == "incr":
            admin("SET", "counter", 0)
        before = admin.info()
        timing = await workload(conns, name, rounds, 1.25 if persistence else 0)
        after = admin.info()

        def delta(key):
            return int(after[key]) - int(before[key])

        hits, misses = delta("hits"), delta("misses")
        if delta("commands") != timing["requests"] + 1:  # one INFO
            raise RuntimeError("command count mismatch")
        if misses or hits * 10 != timing["requests"] * READS[name]:
            raise RuntimeError("unexpected read count or miss")
        if name == "incr" and int(admin("GET", "counter")) != timing["requests"]:
            raise RuntimeError("incorrect final counter")
        if mode == "periodic" and delta("periodic_flushes") < 1:
            raise RuntimeError("no periodic flush occurred during measurement")
        rows.append(dict(workers=workers, aof=mode, clients=count, workload=name,
                         run=repeat, **timing, estimated_bytes=int(after["estimated_bytes"]),
                         rss_bytes=psutil.Process(process.pid).memory_info().rss if psutil else None,
                         hit_ratio=hits / (hits + misses) if hits + misses else None,
                         read_ops=hits, periodic_flushes=delta("periodic_flushes")))
    return rows


async def trial(exe, workers, mode):
    options = ("--workers", str(workers), "--aof", mode, "--queue", "2048",
               "--timeout", "300")
    rows = []
    with tempfile.TemporaryDirectory() as root, server(exe, root, *options) as (port, process):
        with contextlib.closing(Client(port)) as admin:
            for i in range(100):
                if admin("SET", i, VALUE) != b"OK":
                    raise RuntimeError("preload failure")
            conns = []
            try:
                for count in (COUNTS if mode == "off" else [10]):
                    while len(conns) < count:
                        batch = min(40, count - len(conns))
                        awaitables = [asyncio.open_connection("127.0.0.1", port) for _ in range(batch)]
                        opened = await asyncio.gather(*awaitables, return_exceptions=True)
                        conns.extend(pair for pair in opened if isinstance(pair, tuple))
                        for result in opened:
                            if isinstance(result, BaseException):
                                raise result
                    for name in (READS if mode == "off" else ["set"]):
                        rows.extend(await measure(conns, name, admin, process, workers, mode))
                    print(workers, mode, count, flush=True)
            finally:
                for _, writer in conns:
                    writer.close()
                await asyncio.gather(*(w.wait_closed() for _, w in conns))
    return rows


async def main(exe, results):
    rows = []
    for workers, mode in [(1, "off"), (4, "off"), (4, "buffered"),
                          (4, "periodic"), (4, "durable")]:
        rows.extend(await asyncio.wait_for(trial(exe, workers, mode), 300))
    results.mkdir(parents=True, exist_ok=True)
    with (results / "runs.csv").open("w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=rows[0])
        writer.writeheader()
        writer.writerows(rows)
    (results / "runs.json").write_text(json.dumps(rows, indent=2))
    metadata = dict(system=platform.system(), platform=platform.platform(),
                    python=platform.python_version(), cpu=platform.processor(),
                    server=Path(exe).name, methodology=2)
    (results / "environment.json").write_text(json.dumps(metadata, indent=2))


if __name__ == "__main__":
    asyncio.run(main(sys.argv[1], Path(sys.argv[2]) if len(sys.argv) > 2 else Path("results/latest")))
