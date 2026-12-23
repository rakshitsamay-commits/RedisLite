"""Adversarial local regression cases. Every server runs on disposable data."""
import collections
import concurrent.futures
import contextlib
import os
from pathlib import Path
import random
import subprocess
import sys
import tempfile
import threading
import time
import unittest

from system_test import Client, frame, server

EXE = Path(sys.argv.pop(1)).resolve()
CLI = EXE.with_name("client" + EXE.suffix)


class Audit(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.log = self.root / "store.aof"

    @contextlib.contextmanager
    def running(self, *args):
        with server(EXE, self.root, "--log", "error", *args) as (port, _):
            with contextlib.closing(Client(port)) as client:
                yield client

    def test_fixture_reports_unexpected_exit(self):
        with self.assertRaises(RuntimeError):
            with server(EXE, self.root) as (_, child):
                child.kill()
                child.wait(10)

    def test_cli_rejects_partial_port(self):
        with server(EXE, self.root) as (port, _):
            result = subprocess.run([CLI, "127.0.0.1", str(port) + "oops"],
                                    input="PING\nQUIT\n", text=True,
                                    capture_output=True, timeout=10)
            self.assertNotEqual(result.returncode, 0)
            self.assertNotIn("PONG", result.stdout)

    def test_unsigned_frame_lengths(self):
        with self.running() as c:
            c.sock.sendall(b"*3\r\n$3\r\nSET\r\n$1\r\nx\r\n$-0\r\n\r\n")
            self.assertTrue(c.stream.readline().startswith(b"-ERR protocol"))
            self.assertEqual(c.stream.read(1), b"")

    def test_impossible_frame_rejected_without_body(self):
        with self.running() as c:
            c.sock.settimeout(2)
            c.sock.sendall(b"*1\r\n$1048576\r\n")
            self.assertTrue(c.stream.readline().startswith(b"-ERR protocol"))

    def test_oversize_mget_is_side_effect_free(self):
        with self.running("--keys", "2") as c:
            c("SET", "large", b"x" * 950000)
            c("SET", "new", "2")
            with self.assertRaisesRegex(ValueError, "reply too large"):
                c("MGET", "missing", *(["large"] * 9))
            stats = c.info()
            c("SET", "third", "3")
            self.assertEqual((c("EXISTS", "large"), stats["hits"], stats["misses"]),
                             (0, "0", "0"))

    def test_compaction_does_not_truncate_linked_file(self):
        # Simulate a stale staging name sharing storage with a backup.
        backup = self.root / "backup"
        backup.write_bytes(b"preserve")
        try:
            os.link(backup, self.root / "store.aof.tmp")
        except OSError as exc:
            self.skipTest(f"hard link unavailable (errno {exc.errno})")
        with self.running("--aof", "durable") as c:
            c("SET", "x", "new")
            self.assertEqual(c("REWRITEAOF"), b"OK")
        self.assertEqual(backup.read_bytes(), b"preserve")
        with self.running("--aof", "durable") as c:
            self.assertEqual(c("GET", "x"), b"new")

    def test_background_expiry(self):
        with self.running() as c:
            c("SET", "temp", "42")
            c("EXPIRE", "temp", 1)
            time.sleep(1.45)
            # INFO also sweeps at entry. The dedicated counter distinguishes the timer.
            self.assertEqual(c.info()["active_expired"], "1")

    def test_replay_expired_versions_and_recreation(self):
        options = ("--aof", "periodic")
        with self.running(*options) as c:
            for k in ("x", "y", "z"):
                c("SET", k, "base")
                c("EXPIRE", k, 1)
                c("APPEND", k, "+")
            c("SET", "y", "new")
            c("PERSIST", "z")
        time.sleep(1.1)
        with self.running(*options) as c:
            self.assertEqual(c("MGET", "x", "y", "z"), [None, b"new", b"base+"])
            stats = c.info()
            self.assertEqual((stats["expired"], stats["replay_expired"]), ("0", "6"))
            self.assertEqual(c("TTL", "z"), -1)

    def test_truncated_batch_and_second_restart(self):
        options = ("--keys", "2", "--aof", "durable")
        with self.running(*options) as c:
            c("MSET", "A", "v", "B", "w")
            first = self.log.read_bytes()
            c("MSET", "C", "1", "D", "2")
            complete = self.log.read_bytes()
        for cut in (1, 8, 11, 12, 13, len(complete) - len(first) - 1):
            with self.subTest(cut=cut):
                self.log.write_bytes(complete[:len(first) + cut])
                with self.running(*options) as c:
                    self.assertEqual(c("MGET", "A", "B", "C", "D"), [b"v", b"w", None, None])
                    self.assertEqual(self.log.read_bytes(), first)
                    self.assertEqual(c("SET", "E", "5"), b"OK")
                with self.running(*options) as c:
                    self.assertEqual(c("MGET", "A", "B", "E"), [None, b"w", b"5"])

    def test_exclusive_writer_survives_rewrite(self):
        with self.running("--aof", "durable") as c:
            c("SET", "k", "v")
            c("REWRITEAOF")
            other = subprocess.run([EXE, "--dir", self.root, "--aof", "durable"],
                                   capture_output=True, timeout=5)
            self.assertNotEqual(other.returncode, 0)
            self.assertIn(b"AOF", other.stderr)
            self.assertEqual(c("GET", "k"), b"v")

    def test_pipeline_backpressure_and_quit(self):
        with self.running("--workers", "1") as c:
            port = c.sock.getpeername()[1]
            payload = bytes(range(256)) * 2000
            c("SET", "blob", payload)
            c.sock.sendall(frame("GET", "blob") * 12 + frame("PING") * 131 +
                           frame("QUIT") + frame("DEL", "blob"))
            time.sleep(.05)
            for _ in range(12):
                self.assertEqual(c.read(), payload)
            for _ in range(131):
                self.assertEqual(c.read(), b"PONG")
            self.assertEqual(c.read(), b"OK")
            self.assertEqual(c.stream.read(1), b"")
            with contextlib.closing(Client(port)) as other:
                self.assertEqual(other("EXISTS", "blob"), 1)

    def test_randomized_lru_against_model(self):
        rng = random.Random(1701)
        model = collections.OrderedDict()
        keys = [str(i) for i in range(8)]
        def size():
            return sum(96 + len(k) + len(v) for k, v in model.items())

        with self.running("--keys", "4", "--bytes", "435") as c:
            for _ in range(400):
                k = rng.choice(keys)
                op = rng.choice(("GET", "DEL", "SET", "MSET", "MSET"))
                if op == "GET":
                    self.assertEqual(c(op, k), model.get(k))
                    if k in model:
                        model.move_to_end(k)
                elif op == "DEL":
                    self.assertEqual(c(op, k), int(model.pop(k, None) is not None))
                else:
                    pairs = [(rng.choice(keys), b"x" * rng.randrange(45))
                             for _ in range(1 if op == "SET" else rng.randint(1, 6))]
                    original = model.copy()
                    protected = {key for key, _ in pairs}
                    for key, value in pairs:
                        model[key] = value
                        model.move_to_end(key)
                    args = [v for pair in pairs for v in pair]
                    while size() > 435 or len(model) > 4:
                        victim = next((key for key in model if key not in protected), None)
                        if victim is None:
                            model = original
                            with self.assertRaisesRegex(ValueError, "memory limit"):
                                c(op, *args)
                            break
                        del model[victim]
                    else:
                        self.assertEqual(c(op, *args), b"OK")
                info = c.info()
                self.assertEqual((int(info["keys"]), int(info["estimated_bytes"])), (len(model), size()))
                for key in keys:
                    self.assertEqual(c("EXISTS", key), int(key in model))
            self.assertEqual(c("MGET", *keys), [model.get(k) for k in keys])

    def test_atomic_pairs_during_rewrite_and_replay(self):
        with server(EXE, self.root, "--aof", "periodic") as (port, _):
            barrier = threading.Barrier(5, timeout=10)
            def run(role):
                with contextlib.closing(Client(port)) as c:
                    barrier.wait()
                    for i in range(100):
                        if role < 3:
                            n = role * 100 + i
                            c("MSET", "a", n, "b", n)
                            c("INCR", "counter")
                        elif role == 3:
                            left, right = c("MGET", "a", "b")
                            self.assertEqual(left, right)
                        elif i % 10 == 0:
                            self.assertEqual(c("REWRITEAOF"), b"OK")
            with concurrent.futures.ThreadPoolExecutor(5) as pool:
                list(pool.map(run, range(5)))
            with contextlib.closing(Client(port)) as c:
                final = c("MGET", "a", "b", "counter")
                self.assertEqual(final[0], final[1])
                self.assertEqual(final[2], b"300")
        with self.running("--aof", "periodic") as c:
            self.assertEqual(c("MGET", "a", "b", "counter"), final)


if __name__ == "__main__":
    unittest.main(verbosity=2)
