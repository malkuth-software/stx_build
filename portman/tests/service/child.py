# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Deliberately finite POSIX child fixtures, run only on a build worker."""
import json
import os
from pathlib import Path
import signal
import sys
import time

mode = sys.argv[1]
if mode == "words":
    info = [os.getcwd(), sys.argv[2:], os.environ.get("PORTMAN_MARK")]
    sys.stdout.buffer.write(json.dumps(info).encode())
elif mode == "duplex":
    # Block on both outputs before consuming stdin. A sequential pump stalls.
    sys.stdout.buffer.write(b"\0\xff" * 524288)
    sys.stdout.buffer.flush()
    sys.stderr.buffer.write(b"\xff\0" * 524288)
    sys.stderr.buffer.flush()
    sys.stdout.buffer.write(sys.stdin.buffer.read())
elif mode == "signal":
    os.kill(os.getpid(), signal.SIGTERM)
elif mode in ("heartbeat", "heartbeat-ok"):
    time.sleep(2.3)
    sys.exit(7 if mode == "heartbeat" else 0)
elif mode == "closed":
    os.close(1)
    os.close(2)
    time.sleep(30)
elif mode == "sleep":
    Path(sys.argv[2]).write_text(str(os.getpid()))
    time.sleep(40)
elif mode == "overflow":
    chunk = b"z" * 65536
    for _ in range(512):
        sys.stderr.buffer.write(chunk)
    sys.stderr.buffer.write(b"!")
elif mode == "block":
    sys.stdout.buffer.write(b"x" * (4 << 20))
elif mode == "descendant":
    # A descendant retains the output handles. If group cancellation failed
    # it will still answer a request after the service has reported a terminal.
    if os.fork() == 0:
        Path("ready").write_text("ready")
        until = time.monotonic() + 15
        while time.monotonic() < until:
            if Path("after").exists():
                Path("survived").write_text("alive")
                break
            time.sleep(0.02)
        os._exit(0)
    time.sleep(30)
elif mode == "no-input":
    sys.stderr.buffer.write(b"closed\x00early\xff")
else:
    sys.exit(9)
