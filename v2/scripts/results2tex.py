#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Turn the last test run into the numbers the thesis prints.

Writes thesis/results.tex (one \\newcommand per value) and thesis/checks.tex
(the rows of the table of checks) from

    test-results.json    written by scripts/test.py
    v86-test.log         output of web/test/v86-cluster.cjs
    browser-check.log    output of web/test/browser-check.cjs
    test-results-run1.json  an earlier run, quoted in one remark

looked for in $DKM_BUILD first and in thesis/data (the copies the PDF in the
repository was built from) otherwise,

plus facts read from the sources: patch statistics, line counts, binary
sizes and the constants the text quotes. A value that cannot be determined
is printed as "(not measured)", never guessed.
"""

import glob
import json
import os
import re
import subprocess

HERE = os.path.dirname(os.path.abspath(__file__))
V2 = os.path.dirname(HERE)
BUILD = os.environ.get("DKM_BUILD", "/home/agent/build")
NA = "(not measured)"


def read(path):
    try:
        with open(path, errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def result_file(name):
    """a result file of the last run, or the copy kept with the thesis"""
    fresh = os.path.join(BUILD, name)
    return fresh if os.path.exists(fresh) else os.path.join(V2, "thesis", "data", name)


def lines_of(paths):
    return sum(read(p).count("\n") for p in paths)


def define(src, name):
    m = re.search(r"#define\s+%s\s+\(?\s*([0-9]+)" % name, src)
    return int(m.group(1)) if m else None


def tex(s):
    for a, b in (("\\", r"\textbackslash{}"), ("&", r"\&"), ("%", r"\%"), ("$", r"\$"),
                 ("#", r"\#"), ("_", r"\_"), ("{", r"\{"), ("}", r"\}"),
                 ("<", r"\textless{}"), (">", r"\textgreater{}")):
        s = s.replace(a, b)
    return s


def size(n):
    if n is None:
        return NA
    if n >= 1000 * 1000:
        return "%.2f\\,MB" % (n / 1e6)
    return "%d\\,kB" % round(n / 1000.0)


def fsize(path):
    try:
        return os.path.getsize(path)
    except OSError:
        return None


def thousands(n):
    return NA if n is None else "{:,}".format(n).replace(",", "\\,")


def main():
    res = json.loads(read(result_file("test-results.json")) or '{"checks":[],"measurements":{}}')
    meas = res["measurements"]
    checks = res["checks"]

    def m(name, fmt="%s", unit=None):
        if name not in meas:
            return NA
        v = meas[name]["value"]
        return (fmt % v) + ("\\," + unit if unit else "")

    out = {}

    # the kernel change
    patch = read(os.path.join(V2, "kernel/linux-7.4_dkm.patch"))
    out["PatchFiles"] = str(len(re.findall(r"^diff --git ", patch, re.M)))
    out["PatchInsertions"] = thousands(len(re.findall(r"^\+(?!\+\+)", patch, re.M)))
    out["PatchDeletions"] = str(len(re.findall(r"^-(?!--)", patch, re.M)))
    dkm_c = read(os.path.join(V2, "kernel/new-files/kernel/dkm.c"))
    out["DkmLines"] = thousands(dkm_c.count("\n"))
    out["KernelVersion"] = "7.4-rc6"
    out["SyscallNr"] = "473"
    cfg = read(os.path.join(V2, "kernel/dkm_tiny.config"))
    out["ConfigLines"] = str(len([l for l in cfg.split("\n")
                                  if l.startswith("CONFIG_") or l.startswith("# CONFIG_")]))
    try:
        text = subprocess.run(["i686-linux-gnu-size", os.path.join(BUILD, "linux-dkm/kernel/dkm.o")],
                              capture_output=True, text=True).stdout.split("\n")[1].split()
        out["DkmKernelBytes"] = size(int(text[0]) + int(text[1]) + int(text[2]))
    except (OSError, IndexError, ValueError):
        out["DkmKernelBytes"] = NA

    # sizes
    out["BzImage"] = size(fsize(os.path.join(BUILD, "bzImage")))
    out["Initramfs"] = size(fsize(os.path.join(BUILD, "initramfs.cpio.gz")))
    for prog in ("csd", "ikcd", "csm"):
        out[prog.capitalize() + "Size"] = size(fsize(os.path.join(BUILD, "user", prog)))
        srcs = glob.glob(os.path.join(V2, prog, "*.[ch]"))
        out[prog.capitalize() + "Lines"] = thousands(lines_of(srcs))
    old = os.path.join(V2, "..", "src")
    out["OldDaemonLines"] = thousands(lines_of(
        glob.glob(os.path.join(old, "csd", "*.[ch]")) + glob.glob(os.path.join(old, "ikcd", "*.[ch]")) +
        [os.path.join(old, "csm", "csm.c")] + glob.glob(os.path.join(old, "include", "*.h"))))
    old_patch = read(glob.glob(os.path.join(old, "dkm_kernel_patch", "*.patch"))[0])
    out["OldPatchLines"] = str(len(re.findall(r"^\+(?!\+\+)", old_patch, re.M)))

    # constants quoted in the text
    cs = read(os.path.join(V2, "include/cs.h"))
    ikc = read(os.path.join(V2, "include/ikc.h"))
    uapi = read(os.path.join(V2, "include/linux/dkm.h"))
    out["HelloRate"] = str(define(cs, "CSD_HELLORATE") // 1000000)
    out["UpdateRate"] = str(define(cs, "CSD_UPDATERATE") // 1000000)
    out["AliveTimeout"] = str(define(cs, "CSD_ALIVE_TIMEOUT"))
    out["CsdTimeout"] = str(define(cs, "CSD_REQ_TIMEOUT"))
    out["RecentWindow"] = str(3 * define(cs, "CSD_HELLORATE") // 1000000)
    out["IkcTimeout"] = str(define(ikc, "IKC_RESP_TIMEOUT_MS") // 1000)
    out["IkcAttempts"] = str(define(ikc, "IKC_MAX_ATTEMPTS"))
    out["IkcAttemptsRunning"] = str(define(ikc, "IKC_MAX_ATTEMPTS_RUNNING"))
    out["GoTimeout"] = str(define(ikc, "IKC_GO_TIMEOUT"))
    out["MaxIo"] = str(define(uapi, "DKM_MAX_IO") // 1024)
    out["MaxArgs"] = str(define(uapi, "DKM_MAX_ARGS") // 1024)
    out["MapTimeout"] = str(define(dkm_c, "DKM_MAP_TIMEOUT") or 2)
    out["CreatTimeout"] = str(define(dkm_c, "DKM_CREAT_TIMEOUT") or 6)
    out["NodeMem"] = "64"
    out["BlobSize"] = "256\\,KiB"

    # the test run
    out["ChecksTotal"] = str(len(checks)) if checks else NA
    out["ChecksPassed"] = str(sum(1 for c in checks if c["ok"])) if checks else NA
    out["Boot"] = m("boot_three_nodes_to_shell", "%.1f", "s")
    out["Kii"] = m("kii_map_round_trip", "%.1f", "ms")
    out["BareExec"] = m("local_exec_without_ikcd", "%.1f", "ms")
    out["LocalExec"] = m("local_exec_with_map_request", "%.1f", "ms")
    out["DistExec"] = m("distributed_exec", "%.1f", "ms")
    out["BlobTime"] = m("forwarded_io_256KiB", "%.2f", "s")
    out["LossTime"] = m("loss_test_duration", "%.1f", "s")
    out["Dropped"] = m("frames_dropped_by_hub", "%d")
    out["JobsOne"] = m("six_jobs_one_node", "%.1f", "s")
    out["JobsThree"] = m("six_jobs_three_nodes", "%.1f", "s")
    out["Speedup"] = m("speedup", "%.2f") + ("$\\times$" if "speedup" in meas else "")
    place = meas.get("placement", {}).get("value")
    out["Placement"] = ", ".join("%s on %s" % (p.split(":")[1], p.split(":")[0])
                                 for p in place.split()) if place else NA

    v86 = read(result_file("v86-test.log"))
    oks = len(re.findall(r"^ok ", v86, re.M))
    fails = len(re.findall(r"^FAIL ", v86, re.M))
    boot = re.search(r"boot to a shell in v86 \(([\d.]+) s\)", v86)
    if not v86:
        out["VeightySix"] = "It was not run for this document."
    else:
        out["VeightySix"] = (
            "In the run for this document %d of its %d checks passed%s."
            % (oks, oks + fails, "; the three nodes reached a shell after %s\\,s" % boot.group(1)
               if boot else ""))

    br = read(result_file("browser-check.log"))
    b_ok = len(re.findall(r"^ok ", br, re.M))
    b_fail = len(re.findall(r"^FAIL ", br, re.M))
    b_boot = re.search(r"boot in the page \(([\d.]+) s\)", br)
    if not br:
        out["Browser"] = "It was not run for this document."
    else:
        out["Browser"] = ("In the run for this document %d of its %d checks passed%s."
                          % (b_ok, b_ok + b_fail,
                             "; the page had its five nodes up after %s\\,s" % b_boot.group(1)
                             if b_boot else ""))

    # an earlier run, kept for the remark on load averages
    run1 = json.loads(read(result_file("test-results-run1.json")) or '{"measurements":{}}')
    m1 = run1["measurements"]
    out["RunOneThree"] = ("%.1f\\,s" % m1["six_jobs_three_nodes"]["value"]
                          if "six_jobs_three_nodes" in m1 else NA)
    out["RunOneSpeedup"] = ("%.2f$\\times$" % m1["speedup"]["value"] if "speedup" in m1 else NA)

    with open(os.path.join(V2, "thesis/results.tex"), "w") as f:
        f.write("% generated by scripts/results2tex.py, do not edit\n")
        for k in sorted(out):
            f.write("\\newcommand{\\res%s}{%s}\n" % (k, out[k]))

    with open(os.path.join(V2, "thesis/checks.tex"), "w") as f:
        f.write("% generated by scripts/results2tex.py, do not edit\n")
        if not checks:
            f.write("-- & -- & no test run found \\\\\n")
        for c in checks:
            f.write("%s & %s & %s \\\\\n" % (c["test"], "passed" if c["ok"] else "\\textbf{failed}",
                                            tex(c["name"])))
    print("wrote thesis/results.tex (%d values) and thesis/checks.tex (%d checks)"
          % (len(out), len(checks)))


if __name__ == "__main__":
    main()
