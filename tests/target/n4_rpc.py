#!/usr/bin/env python3
"""The rpc-accel development plug-in against simnpu, with one client binary. The guest reaches the host process through QEMU's
user-mode network (the host's loopback is 10.0.2.2 there). Prints "N4RPC <check>: PASS|FAIL"; exit 0 only if all pass.
Nothing here asserts a time: every wait polls a bounded number of times.

    n4_rpc.py --phase sim --vm DIR --save FILE          boots with simnpu: the client against simnpu
    n4_rpc.py --phase rpc --vm DIR --rpcd PATH --key FILE --port N --compare FILE
                                                        boots with the user-mode network: the same client against the plug-in
"""
import argparse
import importlib.util
import os
import re
import subprocess
import sys
import time

here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("console", os.path.join(here, "..", "..", "image", "m0", "console.py"))
console = importlib.util.module_from_spec(spec)
spec.loader.exec_module(console)

fails = 0


def check(name, ok, detail=""):
    global fails
    print("N4RPC %s: %s %s" % (name, "PASS" if ok else "FAIL", detail))
    sys.stdout.flush()
    fails += 0 if ok else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--phase", choices=["sim", "rpc"], required=True)
    ap.add_argument("--vm", required=True)
    ap.add_argument("--rpcd")
    ap.add_argument("--key")
    ap.add_argument("--save")
    ap.add_argument("--compare")
    ap.add_argument("--port", type=int, default=15556)
    a = ap.parse_args()

    rpcd = None

    def start_rpcd():
        nonlocal rpcd
        rpcd = subprocess.Popen([a.rpcd, "--listen", "127.0.0.1:%d" % a.port, "--key", a.key], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        rpcd.stdout.readline()          # "listening on ..."

    def stop_rpcd():
        nonlocal rpcd
        if rpcd:
            rpcd.terminate()
            rpcd.wait()
            rpcd = None

    try:
        c = console.Console(os.path.join(a.vm, "console.sock"))
        c.read_until(rb"Startup complete", 300)
    except (OSError, TimeoutError, ConnectionError) as e:        # the guest never came up: say so, not a traceback
        print("N4RPC %s phase: the guest did not boot to a console (%s)" % (a.phase, e))
        return 2
    c.buf = b""
    c.s.sendall(b"\r")
    time.sleep(1)

    def guest(cmd, t=120):
        return c.run(cmd, t)

    def n4(tag):
        out, rc = guest("/proc/boot/n4_client", 180)
        lines = [l.strip() for l in out.splitlines() if l.strip().startswith("N4 ")]
        for l in lines:
            print("  [%s] %s" % (tag, l))
        return lines, rc

    try:
        if a.phase == "sim":
            guest("slay -f qcel-server >/dev/null 2>&1; sleep 1")
            guest("/proc/boot/qcel-server >/tmp/s1.log 2>&1 & true")
            guest("sleep 3")
            sim_lines, rc1 = n4("simnpu")
            check("client-passes-on-simnpu", any("N4 result: PASS" in l for l in sim_lines) and rc1 == 0, "%d lines" % len(sim_lines))
            _, rc = guest("/proc/boot/m3_example")
            check("m3-example-passes-on-simnpu", rc == 0)
            guest("slay -f qcel-server; sleep 2")
            if sim_lines:                                     # never leave an empty results file that looks like a result
                with open(a.save, "w") as f:
                    f.write("\n".join(re.sub(r"status \d+", "", l) for l in sim_lines) + "\n")
            else:
                print("N4RPC sim phase produced no client output")
            print("N4RPC result: %s (%d failed)" % ("PASS" if fails == 0 else "FAIL", fails))
            return 1 if fails else 0

        # the guest's network, from the image's own DHCP client
        up = False
        for _ in range(60):
            out, _ = guest("ifconfig vtnet0 2>&1 | grep 'inet '")
            if "10.0.2." in out:
                up = True
                break
            guest("sleep 1")
        check("guest-network-up", up, "")
        if not up:
            return 1

        # the rpc plug-in, the same binaries
        start_rpcd()
        guest("/proc/boot/qcel-server-rpc --rpc 10.0.2.2:%d --rpc-key /proc/boot/rpc.key >/tmp/s2.log 2>&1 & true" % a.port)
        guest("sleep 4")
        rpc_lines, rc2 = n4("rpc")
        check("same-client-passes-on-rpc-accel", any("N4 result: PASS" in l for l in rpc_lines) and rc2 == 0, "%d lines" % len(rpc_lines))
        _, rc = guest("/proc/boot/m3_example")
        check("m3-example-passes-on-rpc-accel", rc == 0)
        try:
            with open(a.compare) as f:
                sim_lines = [l.strip() for l in f if l.strip()]
        except OSError:
            sim_lines = []
        norm = [re.sub(r"status \d+", "", l).strip() for l in rpc_lines]
        if not sim_lines:
            check("both-devices-give-the-same-checks-and-results", False, "the sim phase produced no results to compare with")
        else:
            check("both-devices-give-the-same-checks-and-results", norm == sim_lines and len(sim_lines) > 5, "%d vs %d lines" % (len(norm), len(sim_lines)))
        out, _ = guest("cat /tmp/s2.log")
        check("server-says-development-only-and-non-deterministic", "DEVELOPMENT ONLY" in out and "NOT deterministic" in out)

        # the host process goes away mid-session: the server survives, reports typed failures, and reconnects
        stop_rpcd()
        lines, rc = n4("rpcd-gone")
        check("host-gone-fails-typed-and-terminates", not any("N4 result: PASS" in l for l in lines) and rc != 2)
        out, _ = guest("echo up=$(pidin -p qcel-server-rpc | grep -c qcel-server-rpc)")
        m = re.search(r"up=(\d+)", out)
        check("server-still-running-after-the-host-went-away", bool(m) and int(m.group(1)) >= 1, out.strip()[-40:])
        start_rpcd()
        lines, rc = n4("rpcd-back")
        check("server-reconnects-when-the-host-returns", any("N4 result: PASS" in l for l in lines) and rc == 0)
        guest("slay -f qcel-server-rpc; sleep 2")

        # a server holding the wrong key never gets served
        out, _ = guest("/proc/boot/qcel-server-rpc --rpc 10.0.2.2:%d --rpc-key /proc/boot/rpc_wrong.key >/tmp/s3.log 2>&1; echo rc=$?" % a.port, 120)
        m = re.search(r"rc=(\d+)", out)
        check("wrong-key-server-does-not-start", bool(m) and m.group(1) != "0", out.strip()[-30:])
        # and a key file anyone can read is refused before anything is sent
        out, _ = guest("/proc/boot/qcel-server-rpc --rpc 10.0.2.2:%d --rpc-key /proc/boot/rpc_open.dat >/tmp/s4.log 2>&1; echo rc=$?; echo refused=$(grep -c 'key file' /tmp/s4.log)" % a.port, 60)
        m = re.search(r"rc=(\d+)", out)
        check("key-file-readable-by-others-is-refused", bool(m) and m.group(1) != "0" and "refused=1" in out, out.strip()[-30:])
        stop_rpcd()
    finally:
        stop_rpcd()
    print("N4RPC result: %s (%d failed)" % ("PASS" if fails == 0 else "FAIL", fails))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
