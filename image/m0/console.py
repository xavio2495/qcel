#!/usr/bin/env python3
"""Runs shell commands on a QNX guest started with `run.sh --harness`, over its serial console socket.

    console.py [--vm DIR] [--boot-timeout S] [--timeout S] -- 'cmd1' 'cmd2' ...

Waits for "Startup complete", then runs each command and prints its output and exit status.
Exits 0 if every command exited 0, 1 if any failed, 2 on a harness error (no socket, timeout).
"""
import argparse
import os
import re
import secrets
import socket
import sys
import time


class Console:
    def __init__(self, path, connect_timeout=30.0):
        deadline = time.monotonic() + connect_timeout
        while True:
            try:
                self.s = socket.socket(socket.AF_UNIX)
                self.s.connect(path)
                break
            except OSError:
                self.s.close()
                if time.monotonic() > deadline:
                    raise
                time.sleep(0.5)
        self.buf = b""

    def read_until(self, pattern, timeout):
        rx = re.compile(pattern)
        deadline = time.monotonic() + timeout
        while True:
            m = rx.search(self.buf)
            if m:
                out, self.buf = self.buf[:m.start()], self.buf[m.end():]
                return out, m
            left = deadline - time.monotonic()
            if left <= 0:
                raise TimeoutError(f"no match for {pattern!r} within {timeout}s")
            self.s.settimeout(left)
            try:
                chunk = self.s.recv(65536)
            except socket.timeout:
                continue
            if not chunk:
                raise EOFError("console closed")
            self.buf += chunk

    def run(self, cmd, timeout):
        # A random marker per command, so output that happens to contain a marker cannot end it early.
        tag = secrets.token_hex(6)
        self.s.sendall(f"{cmd}; echo __END_{tag}_$?__\r".encode())
        out, m = self.read_until(rb"__END_" + tag.encode() + rb"_(\d+)__", timeout)
        text = out.decode(errors="replace").replace("\r", "")
        # Drop the echoed command line (everything up to the first newline).
        text = text.split("\n", 1)[1] if "\n" in text else ""
        return text.rstrip("\n"), int(m.group(1))


def main():
    ap = argparse.ArgumentParser()
    here = os.path.dirname(os.path.abspath(__file__))
    vm_root = os.environ.get("QCEL_VM_ROOT", os.path.join(here, "..", "..", "build", "vm"))
    ap.add_argument("--vm", default=os.environ.get("QNX_VM_DIR", os.path.join(vm_root, "qcel-m0")))
    ap.add_argument("--boot-timeout", type=float, default=300)
    ap.add_argument("--timeout", type=float, default=120)
    ap.add_argument("cmds", nargs="+")
    a = ap.parse_args()
    try:
        c = Console(os.path.join(a.vm, "console.sock"))
        # Keep draining the socket while waiting: an unread socket back-pressures the guest's serial port.
        c.read_until(rb"Startup complete", a.boot_timeout)
        c.buf = b""
        c.s.sendall(b"\r")
        time.sleep(1)
        rc = 0
        for cmd in a.cmds:
            out, status = c.run(cmd, a.timeout)
            print(f"$ {cmd}\n{out}\n[exit {status}]", flush=True)
            rc |= status != 0
        return int(rc)
    except (OSError, TimeoutError, EOFError) as e:
        print(f"console: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
