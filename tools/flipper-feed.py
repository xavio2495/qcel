#!/usr/bin/env python3
"""Host-side stand-in for the Flipper Zero: sends machine-state lines to QEMU's second serial port over TCP.

    flipper-feed.py [--host H] [--port P] [--delay S] LINE ...

Each LINE is sent as written plus a newline, for example `STATE carrying` or `POWER battery`. With no hardware this is
how a button press is made; with the real Flipper the same lines arrive from its USB serial port through a COM-to-TCP
bridge on the Windows side, and nothing on the QNX side changes.
"""
import argparse
import socket
import sys
import time


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=15555)
    ap.add_argument("--delay", type=float, default=0.2, help="seconds between lines")
    ap.add_argument("--wait", type=float, default=30, help="seconds to wait for QEMU's port to open")
    ap.add_argument("lines", nargs="+")
    a = ap.parse_args()
    deadline = time.monotonic() + a.wait
    while True:
        try:
            s = socket.create_connection((a.host, a.port), timeout=2)
            break
        except OSError:
            if time.monotonic() > deadline:
                print("flipper-feed: cannot connect to %s:%d" % (a.host, a.port), file=sys.stderr)
                return 1
            time.sleep(0.5)
    for line in a.lines:
        s.sendall(line.encode("ascii", "replace") + b"\n")
        time.sleep(a.delay)
    s.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
