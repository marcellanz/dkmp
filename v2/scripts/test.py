#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Function tests for DKM on a 3-node QEMU cluster.

The 1999 thesis has a chapter "Definition und Ergebnisse der Funktionstests"
that reads "Es sind keine Funktionstests definiert". These are them.

    test.py [--keep] [--only T4,T5] [--json FILE]

Boots a fresh cluster (scripts/cluster.py), runs the tests from the serial
consoles and prints one line per check. Measurements go to the JSON file.
"""

import argparse
import json
import os
import re
import select
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import cluster  # noqa: E402

NODES = 3
results = {"checks": [], "measurements": {}}
failed = 0


def sh(node, command, timeout=60.0):
    status, out = cluster.run_command(node, command, timeout, quiet=True)
    return status, out


def check(test, name, ok, detail=""):
    global failed
    results["checks"].append({"test": test, "name": name, "ok": bool(ok), "detail": detail})
    print("%-4s %-4s %s%s" % (test, "ok" if ok else "FAIL", name,
                              "" if ok or not detail else "\n          " + detail.strip()[:400]))
    if not ok:
        failed += 1


def measure(name, value, unit):
    results["measurements"][name] = {"value": value, "unit": unit}
    print("          %s = %s %s" % (name, value, unit))


def wait_for(node, command, pattern, timeout=40.0):
    deadline = time.time() + timeout
    out = ""
    while time.time() < deadline:
        _, out = sh(node, command, 15)
        if re.search(pattern, out):
            return True, out
        time.sleep(1)
    return False, out


def force(node, target):
    if target:
        sh(node, "csm node%d set .config.force_node node%d" % (node, target))
    else:
        sh(node, "csm node%d del .config.force_node" % node)


def console_keys(node, steps):
    """Type at a console; steps are (bytes, seconds to listen afterwards)."""
    s = cluster.console_socket(node)
    out = b""

    def drain(seconds):
        nonlocal out
        end = time.time() + seconds
        while time.time() < end:
            r, _, _ = select.select([s], [], [], 0.1)
            if r:
                data = s.recv(65536)
                if not data:
                    break
                out += data

    drain(0.3)
    out = b""
    for data, seconds in steps:
        s.sendall(data)
        drain(seconds)
    s.close()
    return out.decode(errors="replace").replace("\r\n", "\n")


def dkm_stat(node, name):
    _, out = sh(node, "cat /proc/dkm")
    m = re.search(r"^%s:\s+(\d+)" % name, out, re.M)
    return int(m.group(1)) if m else -1


def t1_discovery():
    for n in range(1, NODES + 1):
        ok, out = wait_for(n, "csm node%d ls .alive" % n, r"(?=.*node1)(?=.*node2)(?=.*node3)")
        check("T1", "node%d sees all three nodes alive" % n, ok, out)
    ok, out = wait_for(1, "csm node1 tree .node.node2; csm node1 tree .node.node3",
                       r"(?s)node2\.load\.avg1=.*node2\.mem\.total=\d+.*node3\.load\.avg1=")
    check("T1", "node1 holds load and memory values of node2 and node3", ok, out)
    _, out = sh(2, "csm node1 get .node.node1.cpu.nrcpu")
    check("T1", "csm on node2 queries the database of node1", out.strip() == "1", out)
    _, out = sh(1, "csm node1 set .test.key 'some value'; csm node1 get .test.key; "
                   "csm node1 del .test.key; csm node1 get .test.key")
    check("T1", "csm set / get / del", "some value" in out and "error from csd" in out, out)


def t2_capabilities():
    ok, out = wait_for(1, "csm node1 get .app./bin/mandel.capnodes",
                       r"(?=.*node1)(?=.*node2)(?=.*node3)")
    check("T2", "registered application is executable on all nodes", ok, out)
    _, out = sh(1, "cp /bin/whereami /tmp/onlyhere; csm node1 cap /tmp/onlyhere; "
                   "csm node2 cap /tmp/onlyhere; csm node1 cap libnothere.so.1")
    check("T2", "capability request: present here, absent there, unknown library",
          out.split() == ["1", "0", "0"], out)
    sh(3, "rm /bin/dcat")
    ok, out = wait_for(1, "csm node1 get .app./bin/dcat.capnodes", r"^(?!.*node3).*node2", 30)
    check("T2", "node without the binary drops out of capnodes", ok, out)
    before = dkm_stat(1, "exec_distributed")
    force(1, 3)
    _, out = sh(1, "echo local-fallback | dcat")
    force(1, None)
    check("T2", "application is not sent to a node that cannot run it",
          "local-fallback" in out and dkm_stat(1, "exec_distributed") == before, out)


def t3_kii():
    sh(3, "killall ikcd; sleep 1")
    _, out = sh(3, "grep ikcd /proc/dkm; whereami")
    check("T3", "without ikcd every exec is local",
          "not registered" in out and "running on node3" in out and "local" in out, out)
    n = 20
    t0 = time.time()
    sh(3, "i=0; while [ $i -lt %d ]; do whereami >/dev/null; i=$((i+1)); done" % n, 120)
    measure("local_exec_without_ikcd", round((time.time() - t0) * 1000 / n, 1), "ms per process")
    st, out = sh(3, "dkmtest map")
    check("T3", "kii round trip GET_REQ / GET_ARGS / PUT_RESP", st == 0, out)
    m = re.search(r"round trip ([\d.]+) ms", out)
    if m:
        measure("kii_map_round_trip", float(m.group(1)), "ms")
    st, out = sh(3, "dkmtest stall")
    m = re.search(r"after ([\d.]+) s", out)
    check("T3", "unanswered request: exec falls back to local after the timeout",
          st == 0 and m and 1.5 < float(m.group(1)) < 3.5, out)
    st, out = sh(3, "dkmtest map node9")
    check("T3", "remote creation that nobody performs falls back to local",
          st == 0 and "child: exec done" in out, out)
    _, out = sh(3, "dkmtest die; sleep 1; grep -e ikcd -e pending /proc/dkm")
    check("T3", "daemon death fails pending requests and unregisters",
          "child: exec done" in out and "not registered" in out and
          re.search(r"requests_pending:\s+0", out), out)
    sh(3, "ikcd >/var/log/ikcd.log 2>&1 & sleep 1")
    _, out = sh(3, "grep ikcd /proc/dkm")
    check("T3", "ikcd registers again", re.search(r"ikcd:\s+\d+", out), out)


def t4_distribution():
    force(1, None)
    _, out = sh(1, "whereami")
    sh(1, "sleep 7")    # let the arbiter forget the placement above
    _, out = sh(1, "whereami")
    check("T4", "idle node runs its program itself", "running on node1" in out, out)
    sh(1, "burn 25 &")
    ok, out = wait_for(1, "csm node1 get .node.node1.load.active", r"^[1-9]", 15)
    check("T4", "csd notices the local load", ok, out)
    _, out = sh(1, "whereami")
    m = re.search(r"running on (node[23]) as pid (\d+), distributed from node1 \(pid (\d+)", out)
    check("T4", "loaded node sends the program to another node", m, out)
    check("T4", "its output appears on the terminal it was started from",
          "stdout is a terminal" in out and "hostname says node1" in out, out)

    _, out = sh(1, "whereami --sleep 6 >/tmp/w.out & sleep 2; cat /proc/$!/dkm; "
                   "grep shadow: /proc/dkm; wait")
    role = re.search(r"role:\s+shadow", out)
    m = re.search(r"r_node:\s+node(\d)\s+r_pid:\s+(\d+)", out)
    check("T4", "origin task is a shadow task (/proc/<pid>/dkm, /proc/dkm)",
          role and m and "shadow:" in out, out)
    if m:
        # the process is gone by now on the remote node; start another to look at it
        target = int(m.group(1))
        force(1, target)
        sh(1, "whereami --sleep 6 >/dev/null &")
        time.sleep(2)
        _, out = sh(target, "for p in $(pidof whereami); do cat /proc/$p/dkm; done")
        check("T4", "remote task is a distributed task", re.search(r"role:\s+distributed", out)
              and re.search(r"o_node:\s+node1", out), out)
        force(1, None)
    sh(1, "killall burn; wait")


def t5_transparency():
    force(1, 2)
    st, out = sh(1, "whereami --exit 42")
    check("T5", "exit status of the distributed process reaches the parent",
          st == 42 and "running on node2" in out, "status %s\n%s" % (st, out))
    _, out = sh(1, "echo through-a-pipe | dcat")
    check("T5", "stdin and stdout through pipes", "through-a-pipe" in out, out)
    _, out = sh(1, "echo only-on-node1 > /tmp/origin.txt; dcat /tmp/origin.txt; "
                   "dcat /tmp/missing; echo rc=$?")
    _, out2 = sh(2, "ls /tmp/origin.txt")
    check("T5", "open() is forwarded: a file that exists only on the origin node",
          "only-on-node1" in out and "No such file" in out and "rc=1" in out and
          "No such file" in out2, out + out2)
    _, out = sh(1, "cd /tmp; echo relative > rel.txt; dcat rel.txt")
    check("T5", "relative paths resolve in the origin's working directory", "relative" in out, out)
    _, out = sh(1, "dcat < /tmp/origin.txt > /tmp/copy.txt; cat /tmp/copy.txt")
    check("T5", "redirection to and from files on the origin node", "only-on-node1" in out, out)

    sh(1, "dd if=/dev/urandom of=/tmp/blob bs=1024 count=256 2>/dev/null")
    t0 = time.time()
    _, out = sh(1, "dcat /tmp/blob | md5sum; md5sum < /tmp/blob", 120)
    dt = time.time() - t0
    sums = re.findall(r"^([0-9a-f]{32})", out, re.M)
    check("T5", "256 KiB read and written through the shadow task unchanged",
          len(sums) == 2 and sums[0] == sums[1], out)
    if len(sums) == 2:
        measure("forwarded_io_256KiB", round(dt, 2), "s")

    _, out = sh(1, "whereami --sleep 30 & sleep 2; kill -TERM $!; wait $!; echo rc=$?")
    check("T5", "SIGTERM to the shadow task ends the distributed process (status 143)",
          "rc=143" in out, out)
    _, out = sh(1, "whereami --sleep 30 & sleep 2; kill -KILL $!; wait $!; echo rc=$?; sleep 1")
    _, out2 = sh(2, "pidof whereami; echo left=$?")
    check("T5", "SIGKILL to the shadow task takes the distributed process with it",
          "rc=137" in out and "left=1" in out2, out + out2)

    out = console_keys(1, [(b"dcat; echo rc=$?\n", 1.5), (b"typed line\n", 1.0),
                           (b"\x04", 1.5)])
    check("T5", "terminal input reaches the distributed process; Ctrl-D ends it",
          out.count("typed line") == 2 and "rc=0" in out, out)
    out = console_keys(1, [(b"mandel -q -i 100000 -r 1000; echo rc=$?\n", 3.0),
                           (b"\x03", 2.0)])
    _, out2 = sh(2, "pidof mandel; echo left=$?")
    check("T5", "Ctrl-C on the terminal interrupts the distributed process",
          "^C" in out and "left=1" in out2, out + out2)
    _, out = sh(1, "matrix -t 2 -r 10 > /tmp/saver.out; echo rc=$?; wc -c < /tmp/saver.out")
    m = re.search(r"rc=0\s+(\d+)", out)
    _, out2 = sh(1, "grep -c 'on node2 (distributed from node1)' /tmp/saver.out")
    check("T5", "a full-screen program draws through the shadow task (matrix, 2 s)",
          m and int(m.group(1)) > 2000 and out2.strip() == "1", out + out2)
    _, out = sh(1, "matrix -r 10 > /tmp/saver.out & sleep 2; kill -INT $!; wait $!; echo rc=$?; "
                   "tail -c 6 /tmp/saver.out | hexdump -C | head -1")
    check("T5", "a forwarded signal runs the program's handler on the remote node (clean exit)",
          "rc=0" in out and "3f 32 35 68" in out, out)
    _, out = sh(1, "grep -e pending -e shadow: /proc/dkm")
    check("T5", "no request and no shadow task left behind",
          re.search(r"requests_pending:\s+0", out) and "shadow:" not in out, out)

    # latency of a distributed exec, start to exit status
    n = 20
    t0 = time.time()
    _, out = sh(1, "i=0; while [ $i -lt %d ]; do whereami >/dev/null; i=$((i+1)); done" % n, 120)
    measure("distributed_exec", round((time.time() - t0) * 1000 / n, 1), "ms per process")
    force(1, 1)
    t0 = time.time()
    sh(1, "i=0; while [ $i -lt %d ]; do whereami >/dev/null; i=$((i+1)); done" % n, 120)
    measure("local_exec_with_map_request", round((time.time() - t0) * 1000 / n, 1),
            "ms per process")
    force(1, None)


def t6_loss():
    force(1, 2)
    sh(1, "seq 1 3000 > /tmp/seq.txt")
    _, ref = sh(1, "md5sum < /tmp/seq.txt")
    cluster.hub_command("drop 20 7876")
    ok_runs = 0
    lines = []
    t0 = time.time()
    for i in range(10):
        st, out = sh(1, "whereami --exit 7", 60)
        lines.append(out.count("whereami: running on node2"))
        if st == 7:
            ok_runs += 1
    check("T6", "20 %% loss: 10 distributed runs, each with the right status (%d/10)" % ok_runs,
          ok_runs == 10)
    check("T6", "20 % loss: no output duplicated or lost", lines == [1] * 10, str(lines))
    _, out = sh(1, "dcat /tmp/seq.txt | md5sum", 180)
    check("T6", "20 % loss: forwarded file arrives unchanged",
          ref.split()[0] in out, out)
    measure("loss_test_duration", round(time.time() - t0, 1), "s")
    stats = cluster.hub_command("stats")
    cluster.hub_command("drop 0")
    m = re.search(r"dropped=(\d+)", stats)
    measure("frames_dropped_by_hub", int(m.group(1)) if m else -1, "frames")
    force(1, None)
    _, out = sh(1, "grep -e pending -e shadow: /proc/dkm")
    check("T6", "nothing left pending after the loss test",
          re.search(r"requests_pending:\s+0", out) and "shadow:" not in out, out)


def t7_throughput():
    jobs = 6
    job = "mandel -q -i 20000 -r 30"

    def run(label):
        cmd = " ".join(["%s > /tmp/m%d.out &" % (job, i) for i in range(jobs)])
        t0 = time.time()
        sh(1, cmd + " wait", 600)
        dt = time.time() - t0
        _, out = sh(1, "cat /tmp/m*.out")
        where = sorted(re.findall(r"on (node\d)", out))
        sums = set(re.findall(r"checksum (\d+)", out))
        check("T7", "%s: %d jobs finished with the same result" % (label, jobs),
              len(where) == jobs and len(sums) == 1, out)
        return dt, where

    # The distributed run comes first, while the load averages are still low:
    # a node that has just been busy is avoided for about a minute.
    force(1, None)
    time.sleep(8)
    dist, where = run("distributed by load")
    measure("six_jobs_three_nodes", round(dist, 1), "s")
    measure("placement", " ".join("%s:%d" % (n, where.count(n)) for n in sorted(set(where))), "jobs")
    force(1, 1)
    local, _ = run("all on node1")
    measure("six_jobs_one_node", round(local, 1), "s")
    force(1, None)
    measure("speedup", round(local / dist, 2), "x")
    check("T7", "the jobs were spread over more than one node", len(set(where)) > 1, str(where))


TESTS = [("T1", t1_discovery), ("T2", t2_capabilities), ("T3", t3_kii),
         ("T4", t4_distribution), ("T5", t5_transparency), ("T6", t6_loss),
         ("T7", t7_throughput)]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--keep", action="store_true", help="leave the cluster running")
    ap.add_argument("--reuse", action="store_true", help="use the running cluster")
    ap.add_argument("--only", help="comma separated list of tests, e.g. T4,T5")
    ap.add_argument("--json", default=os.path.join(cluster.BUILD, "test-results.json"))
    args = ap.parse_args()
    only = args.only.split(",") if args.only else None

    script = os.path.join(HERE, "cluster.py")
    if not args.reuse:
        subprocess.run([sys.executable, script, "down"], stdout=subprocess.DEVNULL)
        t0 = time.time()
        subprocess.run([sys.executable, script, "up", "-n", str(NODES)], check=True)
        measure("boot_three_nodes_to_shell", round(time.time() - t0, 1), "s")
    for f, key in (("bzImage", "bzImage_size"), ("initramfs.cpio.gz", "initramfs_size")):
        try:
            measure(key, os.path.getsize(os.path.join(cluster.BUILD, f)), "bytes")
        except OSError:
            pass

    for name, func in TESTS:
        if only and name not in only:
            continue
        try:
            func()
        except Exception as e:  # keep going: one broken test should not hide the rest
            check(name, "test ran to completion", False, repr(e))

    with open(args.json, "w") as f:
        json.dump(results, f, indent=2)
    total = len(results["checks"])
    print("\n%d checks, %d failed; results in %s" % (total, failed, args.json))
    if not args.keep and not args.reuse:
        subprocess.run([sys.executable, script, "down"], stdout=subprocess.DEVNULL)
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
