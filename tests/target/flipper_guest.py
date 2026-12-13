#!/usr/bin/env python3
"""The guest side of the Flipper bridge. QEMU's second 16550 is a TCP socket on 127.0.0.1 (reachable from Windows through
WSL2's localhost forwarding); the image's devc-ser8250 serves it as /dev/ser2; the daemon reads machine-state lines from it.

    flipper_guest.py --vm DIR --port N --selftest TRANSCRIPT_WIN_PATH BRIDGE_WIN_PATH
        plays a recorded `input dump` transcript through the real Windows bridge (powershell.exe) and checks the guest's mode
        changes while the button is held and returns when it is released. No Flipper involved.
    flipper_guest.py --vm DIR --port N --watch MINUTES BRIDGE_WIN_PATH
        for the person with the Flipper: prints the command to run on Windows, then shows the guest's mode as it changes.
"""
import argparse
import importlib.util
import os
import subprocess
import sys
import time

here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("console", os.path.join(here, "..", "..", "image", "m0", "console.py"))
console = importlib.util.module_from_spec(spec)
spec.loader.exec_module(console)

POWERSHELL = "powershell.exe"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--vm", required=True)
    ap.add_argument("--port", type=int, default=15555)
    ap.add_argument("--selftest", nargs=2, metavar=("TRANSCRIPT", "BRIDGE"))
    ap.add_argument("--watch", nargs=2, metavar=("MINUTES", "BRIDGE"))
    a = ap.parse_args()
    if bool(a.selftest) == bool(a.watch):
        ap.error("give exactly one of --selftest and --watch")

    c = console.Console(os.path.join(a.vm, "console.sock"))
    c.read_until(rb"Startup complete", 300)
    c.buf = b""
    c.s.sendall(b"\r")
    time.sleep(1)
    guest = c.run

    # The real server and the real daemon, reading /dev/ser2.
    guest("/proc/boot/qcel-server --manifest /proc/boot/m8_modes.manifest 2>/tmp/s.log & true", 60)
    guest("sleep 3", 60)
    guest("/proc/boot/qcel-modes --modes /proc/boot/g_modes.toml --server /dev/qcel/0 --serial /dev/ser2 --tick-ms 200 2>/tmp/m.log & true", 60)
    guest("sleep 2", 60)

    def status():
        out, _ = guest("head -1 /dev/qcel/mode", 60)
        lines = [l for l in out.strip().splitlines() if l.startswith("mode=")]
        return lines[-1] if lines else ""

    def wait_for(sub, tries=40):
        for _ in range(tries):
            st = status()
            if sub in st:
                return True, st
            guest("sleep 1", 60)
        return False, status()

    if a.selftest:
        transcript, bridge = a.selftest
        fails = 0

        def check(name, ok, detail=""):
            nonlocal fails
            print("FLIPPER %s: %s %s" % (name, "PASS" if ok else "FAIL", detail))
            fails += 0 if ok else 1

        ok, st = wait_for("mode=balanced", 10)
        check("daemon-up-in-the-default-mode", ok, st)
        # Windows PowerShell connects to 127.0.0.1:PORT, which WSL2 forwards to QEMU's listening socket.
        p = subprocess.Popen([POWERSHELL, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", bridge, "-InputFile", transcript,
                              "-TcpHost", "127.0.0.1", "-TcpPort", str(a.port), "-ConnectSeconds", "30", "-TestEventDelayMs", "4000"],
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        ok, st = wait_for("mode=deadline-first")
        check("button-held-puts-the-guest-in-its-mapped-mode", ok, st)
        ok, st = wait_for("mode=balanced")
        check("button-released-returns-it", ok, st)
        try:
            out, _ = p.communicate(timeout=60)
        except subprocess.TimeoutExpired:
            p.kill()
            out, _ = p.communicate()
        check("bridge-exits-clean", p.returncode == 0, (out or b"").decode("ascii", "replace").strip().splitlines()[-1:].__str__())
        out, _ = guest("cat /tmp/m.log", 60)
        check("daemon-took-the-lines", "machine" in out or "reason machine" in out, "")
        print("FLIPPER result: %s (%d failed)" % ("PASS" if fails == 0 else "FAIL", fails))
        return 1 if fails else 0

    minutes, bridge = int(a.watch[0]), a.watch[1]
    try:
        ports = subprocess.run([POWERSHELL, "-NoProfile", "-Command", "[System.IO.Ports.SerialPort]::GetPortNames()"],
                               capture_output=True, text=True, timeout=30).stdout.split()
    except Exception:
        ports = []
    print("")
    print("The guest is up and its daemon reads machine-state lines from QEMU's serial port 127.0.0.1:%d." % a.port)
    print("COM ports Windows reports now: %s" % (" ".join(ports) or "(none; plug the Flipper in and close qFlipper)"))
    print("In Windows PowerShell, with the Flipper connected (replace COM5 with its port):")
    print("")
    print('  powershell -NoProfile -ExecutionPolicy Bypass -File "%s" -Port COM5' % bridge)
    print("")
    print("Or, with the Flipper on a Mac that has Remote Login on and this machine's ssh key (in a second WSL terminal):")
    print("")
    print("  tools/flipper-relay.sh --ssh you@your-mac --port /dev/cu.usbmodemflip_XXXX1 --tcp-port %d" % a.port)
    print("")
    print("Hold OK on the Flipper: the mode below should change to the mapped one, and back when you let go.")
    print("-- watching for %d minute(s); Ctrl+C here stops" % minutes)
    sys.stdout.flush()
    end = time.monotonic() + minutes * 60
    last = None
    while time.monotonic() < end:
        st = status()
        if st != last:
            print(time.strftime("%H:%M:%S ") + st)
            sys.stdout.flush()
            last = st
        time.sleep(1)
    return 0


if __name__ == "__main__":
    sys.exit(main())
