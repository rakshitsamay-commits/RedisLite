"""Opt-in format-boundary check. Allow 1 GiB free RAM and 200 MiB scratch space."""
from contextlib import closing
from pathlib import Path
import sys
import tempfile

from system_test import Client, server


def probe(exe):
    count = 130
    options = ("--keys", str(count), "--bytes", "170000000",
               "--aof", "buffered", "--timeout", "60")

    def key(i):
        return str(i).encode() + b"k" * 1047000

    with tempfile.TemporaryDirectory() as root:
        with server(exe, root, *options) as (port, _), closing(Client(port)) as c:
            for i in range(count):
                if c("SET", key(i), "ok") != b"OK":
                    raise RuntimeError("preload failed")
            args = [arg for i in range(count) for arg in (str(i), "v")]
            try:
                c("MSET", *args)
            except ValueError as exc:
                print("MSET", exc, flush=True)
                if b"AOF record too large" not in exc.args[0]:
                    raise
            else:
                raise AssertionError("oversized journal batch accepted")
            if c("DBSIZE") != count or c("EXISTS", 0) or c("GET", key(0)) != b"ok":
                raise AssertionError("failed transaction changed memory")
        with server(exe, root, *options) as (port, _), closing(Client(port)) as c:
            if c("DBSIZE") != count or c("EXISTS", 0) or c("GET", key(0)) != b"ok":
                raise AssertionError("failed transaction changed replay")
            print("Live and recovered key counts:", count)


if __name__ == "__main__":
    probe(Path(sys.argv[1]).resolve())
