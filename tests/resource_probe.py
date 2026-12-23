"""Optional local handle-count probe. Requires psutil. Not a leak detector."""
from contextlib import closing
import json
from pathlib import Path
import sys
import tempfile
import time

import psutil
from system_test import Client, frame, server


def probe(exe):
    samples = []
    with tempfile.TemporaryDirectory() as root, server(
        exe, root, "--aof", "periodic", "--log", "error"
    ) as (port, child), closing(Client(port)) as control:
        proc = psutil.Process(child.pid)
        count = proc.num_handles if sys.platform == "win32" else proc.num_fds
        for batch in range(6):
            for i in range(100):
                with closing(Client(port)) as peer:
                    if i % 2:
                        peer.sock.sendall(frame("SET", "x", i)[:-1])
                    elif peer("PING") != b"PONG" or peer("QUIT") != b"OK":
                        raise RuntimeError("bad client reply")
            if control("REWRITEAOF") != b"OK":
                raise RuntimeError("compaction failed")
            for _ in range(100):
                time.sleep(.02)
                if control.info()["clients"] == "1":
                    break
            else:
                raise RuntimeError("connections were not released")
            samples.append({"connections": (batch + 1) * 100, "handles": count(),
                            "rss_bytes": proc.memory_info().rss})
    return samples


if __name__ == "__main__":
    print(json.dumps(probe(Path(sys.argv[1]).resolve()), indent=2))
