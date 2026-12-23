"""Contract checks for benchmark fixtures, independent of measured performance."""
import asyncio
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "benchmarks"))
import run as bench


class BenchmarkContract(unittest.TestCase):
    def test_mixed_key_coverage(self):
        for count in bench.COUNTS:
            for name in ("mix80", "mix50"):
                with self.subTest(count=count, workload=name):
                    reads, writes = set(), set()
                    rounds = bench.rounds_for(count)
                    for i in range(count):
                        n = 0
                        for j in range(rounds):
                            packet, op = bench.schedule(name, count, i, j)
                            key = packet.split(b"\r\n")[4]
                            (reads if op == "get" else writes).add(key)
                            n += op == "get"
                        self.assertEqual(n * 10, rounds * bench.READS[name])
                    self.assertEqual(len(reads), 100)
                    self.assertEqual(reads, writes)

    def test_invalid_replies_do_not_count(self):
        async def check():
            for op, raw in [("get", b"+OK\r\n"), ("set", b":1\r\n"),
                            ("incr", b":a\r\n"), ("get", b"$32\r\n" + b"w"*32 + b"\r\n")]:
                reader = asyncio.StreamReader()
                reader.feed_data(raw)
                reader.feed_eof()
                with self.assertRaises(RuntimeError):
                    await bench.validate(reader, op)
        asyncio.run(check())


if __name__ == "__main__":
    unittest.main()
