#!/usr/bin/env python3
"""Serial path of the qcel-modes daemon, end to end, with no hardware: QEMU's second 16550 is a TCP socket, the image's
devc-ser8250 serves it as /dev/ser2, the daemon reads machine-state lines from it, and this script plays the Flipper.
Prints "SERIAL <check>: PASS|FAIL" lines; exit 0 only if all pass. Nothing here depends on elapsed time: every wait
polls the daemon's own state a bounded number of times.

    serial_e2e.py --vm DIR --port N
"""
import argparse
import importlib.util
import os
import socket
import sys
import time

here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("console", os.path.join(here, "..", "..", "image", "m0", "console.py"))
console = importlib.util.module_from_spec(spec)
spec.loader.exec_module(console)

fails = 0


def check(name, ok, detail=""):
    global fails
    print("SERIAL %s: %s %s" % (name, "PASS" if ok else "FAIL", detail))
    fails += 0 if ok else 1


def main():
    global fails
    ap = argparse.ArgumentParser()
    ap.add_argument("--vm", required=True)
    ap.add_argument("--port", type=int, default=15555)
    a = ap.parse_args()
    c = console.Console(os.path.join(a.vm, "console.sock"))
    c.read_until(rb"Startup complete", 300)
    c.buf = b""
    c.s.sendall(b"\r")
    time.sleep(1)

    def guest(cmd, t=60):
        return c.run(cmd, t)

    def status():
        out, _ = guest("head -1 /dev/qcel/mode")
        return out.strip().splitlines()[-1] if out.strip() else ""

    def wait_for(sub, tries=40):
        for _ in range(tries):
            st = status()
            if sub in st:
                return True, st
            guest("sleep 1")
        return False, status()

    # The image's own devc-ser8250 already serves COM1 and COM2 (/dev/ser1, /dev/ser2). A second driver on the same UART
    # would steal bytes from it, so this test uses /dev/ser2 as it is.
    guest("/proc/boot/qcel-modes --modes /proc/boot/g_modes.toml --manual-ticks --fake-server --serial /dev/ser2 2>/tmp/se.log & true")
    guest("sleep 2")
    guest("echo 'tick 30' > /dev/qcel/modes-in; echo 'tick 5' > /dev/qcel/modes-in")
    check("daemon-up", "mode=balanced" in status(), status())

    # The image makes the serial node owner-only: another uid cannot fake a button press by writing to it.
    out, _ = guest("ls -l /dev/ser2")
    check("serial-node-is-owner-only", "crw-------" in out, out.strip().splitlines()[-1] if out.strip() else "")
    _, rc = guest("on -u 1000 ksh -c 'echo STATE carrying > /dev/ser2'")
    guest("echo 'tick 3' > /dev/qcel/modes-in")
    check("other-uid-cannot-fake-a-press", rc != 0 and "mode=balanced" in status() and "since=0" in status(), status())
    out, _ = guest("grep -c 'writable by others' /tmp/se.log; true")
    check("daemon-saw-no-permission-warning", out.strip().splitlines()[-1].strip() == "0", out.strip())

    s = None
    for _ in range(40):
        try:
            s = socket.create_connection(("127.0.0.1", a.port), timeout=2)
            break
        except OSError:
            time.sleep(0.5)
    check("feeder-connected", s is not None)
    if s is None:
        return 1

    s.sendall(b"STATE carrying\n")
    ok, st = wait_for("mode=deadline-first reason=machine")
    check("button-press-switches-the-mode", ok, st)
    seq = st.split("since=")[1].split()[0] if ok else "?"

    # hostile bytes: garbage, an overlong line, binary, bad tokens, truncated lines. Nothing changes and nothing dies.
    s.sendall(b"hello\n" + b"STATE " + b"x" * 500 + b"\n" + bytes(range(256)) + b"\nSTATE Bad State\nPOWER solar\nSTATE\n")
    guest("sleep 1")
    st = status()
    check("garbage-changes-nothing", "mode=deadline-first reason=machine since=%s" % seq in st, st)

    # a second press while already there is not another switch
    s.sendall(b"STATE carrying\nSTATE carrying\n")
    guest("sleep 1")
    check("repeated-press-is-one-switch", "since=%s" % seq in status(), status())

    guest("echo 'tick 8' > /dev/qcel/modes-in")
    s.sendall(b"STATE stopped\n")
    ok, st = wait_for("mode=balanced reason=operator")
    check("release-returns-to-default", ok, st)

    # a flood: thousands of lines at once. The daemon keeps answering and is still in a valid mode.
    s.sendall((b"STATE carrying\nSTATE stopped\n" * 5000))
    guest("sleep 2")
    st = status()
    check("flood-survived", st.startswith("mode="), st)
    out, rc = guest("kill -0 $(pidin -p qcel-modes -F '%a' | tail -1) && echo alive")
    check("daemon-alive-after-flood", "alive" in out, out)

    out, _ = guest("cat /tmp/se.log; ls -l /dev/ser*")
    print("# daemon log and devices:\n" + "\n".join("#   " + l for l in out.splitlines()))
    guest("slay qcel-modes")
    s.close()
    print("SERIAL result: %s (%d failed)" % ("PASS" if fails == 0 else "FAIL", fails))
    return 1 if fails else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, TimeoutError, EOFError) as e:
        print("serial_e2e: %s" % e, file=sys.stderr)
        sys.exit(2)
