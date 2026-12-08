#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run a DKM cluster under QEMU (no KVM needed).

    cluster.py up [-n NODES] [--append "extra kernel args"] [--pcap FILE]
    cluster.py down
    cluster.py status
    cluster.py run NODE "shell command" [--timeout SEC]
    cluster.py console NODE          (interactive; leave with Ctrl-])
    cluster.py log NODE [-n LINES]
    cluster.py hub "drop 20 7876" | "stats"

Each node is one qemu-system-i386 process booting the same bzImage and
initramfs with dkm.node=N on the kernel command line. Their NE2000 cards are
connected through scripts/vhub.py. Serial consoles are unix sockets in the
run directory, with everything also written to nodeN.log.
"""

import argparse
import os
import re
import select
import signal
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
BUILD = os.environ.get("DKM_BUILD", "/home/agent/build")
RUN = os.environ.get("DKM_RUN", os.path.join(BUILD, "run"))
HUB_PORT = int(os.environ.get("DKM_HUB_PORT", "7700"))
BEG = "__DKM_BEG__"
MARK = "__DKM_DONE_"


def path(name):
    return os.path.join(RUN, name)


def read_pid(name):
    try:
        with open(path(name)) as f:
            pid = int(f.read().strip())
        os.kill(pid, 0)
        return pid
    except (OSError, ValueError):
        return None


def node_ids():
    ids = []
    if os.path.isdir(RUN):
        for f in os.listdir(RUN):
            m = re.fullmatch(r"node(\d+)\.pid", f)
            if m:
                ids.append(int(m.group(1)))
    return sorted(ids)


def cmd_up(args):
    os.makedirs(RUN, exist_ok=True)
    if read_pid("hub.pid") or any(read_pid("node%d.pid" % i) for i in node_ids()):
        sys.exit("cluster already running; use `cluster.py down` first")
    for f in os.listdir(RUN):
        os.unlink(path(f))

    hub_cmd = [sys.executable, os.path.join(HERE, "vhub.py"),
               "--port", str(HUB_PORT), "--ctl", path("hub.ctl")]
    if args.pcap:
        hub_cmd += ["--pcap", args.pcap]
    hub = subprocess.Popen(hub_cmd, stdout=open(path("hub.log"), "w"),
                           stderr=subprocess.STDOUT, start_new_session=True)
    with open(path("hub.pid"), "w") as f:
        f.write(str(hub.pid))
    time.sleep(0.3)

    kernel = args.kernel or os.path.join(BUILD, "bzImage")
    initrd = args.initrd or os.path.join(BUILD, "initramfs.cpio.gz")
    for n in range(1, args.nodes + 1):
        append = "console=ttyS0 dkm.node=%d %s" % (n, args.append)
        qemu = [
            "qemu-system-i386", "-M", "pc", "-accel", "tcg", "-m", str(args.mem),
            "-display", "none", "-nodefaults", "-no-reboot",
            "-kernel", kernel, "-initrd", initrd, "-append", append,
            "-chardev", "socket,id=con,path=%s,server=on,wait=off,logfile=%s"
            % (path("node%d.sock" % n), path("node%d.log" % n)),
            "-serial", "chardev:con",
            "-netdev", "socket,id=n0,connect=127.0.0.1:%d" % HUB_PORT,
            "-device", "ne2k_pci,netdev=n0,mac=52:54:00:44:4b:%02x" % n,
        ]
        p = subprocess.Popen(qemu, stdin=subprocess.DEVNULL,
                             stdout=open(path("qemu%d.log" % n), "w"),
                             stderr=subprocess.STDOUT, start_new_session=True)
        with open(path("node%d.pid" % n), "w") as f:
            f.write(str(p.pid))

    if not args.no_wait:
        for n in range(1, args.nodes + 1):
            wait_ready(n, args.boot_timeout)
    print("cluster up: %d node(s), run dir %s" % (args.nodes, RUN))


def wait_ready(n, timeout):
    deadline = time.time() + timeout
    log = path("node%d.log" % n)
    while time.time() < deadline:
        try:
            with open(log, errors="replace") as f:
                if "ready" in f.read():
                    return
        except OSError:
            pass
        if not read_pid("node%d.pid" % n):
            sys.exit("node%d: qemu exited, see %s" % (n, path("qemu%d.log" % n)))
        time.sleep(0.2)
    sys.exit("node%d: no shell after %ds, see %s" % (n, timeout, log))


def cmd_down(args):
    for name in ["node%d.pid" % i for i in node_ids()] + ["hub.pid"]:
        pid = read_pid(name)
        if pid:
            try:
                os.kill(pid, signal.SIGTERM)
            except OSError:
                pass
        try:
            os.unlink(path(name))
        except OSError:
            pass
    print("cluster down")


def cmd_status(args):
    print("hub:   %s" % ("pid %d" % read_pid("hub.pid") if read_pid("hub.pid") else "not running"))
    for n in node_ids():
        pid = read_pid("node%d.pid" % n)
        print("node%d: %s" % (n, "pid %d" % pid if pid else "not running"))
    if read_pid("hub.pid"):
        print("hub stats:", hub_command("stats"))


def console_socket(n):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        s.connect(path("node%d.sock" % n))
    except OSError as e:
        sys.exit("node%d: cannot connect to console (%s)" % (n, e))
    return s


def run_command(n, command, timeout=60.0, quiet=False):
    """Run one shell command on node n; return (exit status, output)."""
    s = console_socket(n)
    s.setblocking(False)
    # flush whatever is pending
    time.sleep(0.05)
    try:
        while s.recv(65536):
            pass
    except OSError:
        pass
    s.setblocking(True)
    # The markers are written with an empty quote pair inside, so the tty
    # echo of the command line can never be mistaken for the real markers.
    # The command sits in a brace group that is closed on a line of its own,
    # so it may end in "&".
    s.sendall(('echo __DKM_""BEG__; { %s\n}; echo __DKM_""DONE_$?__\n' % command).encode())
    buf = b""
    deadline = time.time() + timeout
    pat = re.compile((MARK + r"(\d+)__").encode())
    beg = re.compile((BEG + r"\r?\n").encode())
    status = None
    while time.time() < deadline:
        r, _, _ = select.select([s], [], [], 0.2)
        if not r:
            continue
        data = s.recv(65536)
        if not data:
            break
        buf += data
        m = pat.search(buf)
        if m:
            status = int(m.group(1))
            buf = buf[:m.start()]
            break
    if status is None:
        # leave the console usable for the next command
        try:
            s.sendall(b"\x03")
            time.sleep(0.5)
            s.sendall(b"\x03\n")
            time.sleep(0.5)
        except OSError:
            pass
    s.close()
    m = beg.search(buf)
    if m:
        buf = buf[m.end():]
    text = buf.decode(errors="replace").replace("\r\n", "\n")
    if status is None and not quiet:
        sys.stderr.write("node%d: timeout after %ss\n" % (n, timeout))
    return status, text


def cmd_run(args):
    status, out = run_command(args.node, args.command, args.timeout)
    sys.stdout.write(out)
    sys.exit(status if status is not None else 124)


def cmd_console(args):
    import termios
    import tty
    s = console_socket(args.node)
    fd = sys.stdin.fileno()
    old = termios.tcgetattr(fd)
    print("connected to node%d, Ctrl-] to leave" % args.node)
    try:
        tty.setraw(fd)
        s.sendall(b"\n")
        while True:
            r, _, _ = select.select([s, fd], [], [])
            if s in r:
                data = s.recv(4096)
                if not data:
                    break
                os.write(sys.stdout.fileno(), data)
            if fd in r:
                data = os.read(fd, 1024)
                if b"\x1d" in data:
                    break
                s.sendall(data)
    finally:
        termios.tcsetattr(fd, termios.TCSADRAIN, old)
        print()


def cmd_log(args):
    with open(path("node%d.log" % args.node), errors="replace") as f:
        lines = f.read().replace("\r\n", "\n").split("\n")
    print("\n".join(lines[-args.lines:]))


def hub_command(line):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(path("hub.ctl"))
    s.sendall((line + "\n").encode())
    out = s.recv(4096).decode().strip()
    s.close()
    return out


def cmd_hub(args):
    print(hub_command(args.line))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("up")
    p.add_argument("-n", "--nodes", type=int, default=3)
    p.add_argument("--mem", type=int, default=64, help="MB of RAM per node")
    p.add_argument("--append", default="", help="extra kernel command line")
    p.add_argument("--kernel")
    p.add_argument("--initrd")
    p.add_argument("--pcap")
    p.add_argument("--no-wait", action="store_true")
    p.add_argument("--boot-timeout", type=int, default=120)
    p.set_defaults(func=cmd_up)

    sub.add_parser("down").set_defaults(func=cmd_down)
    sub.add_parser("status").set_defaults(func=cmd_status)

    p = sub.add_parser("run")
    p.add_argument("node", type=int)
    p.add_argument("command")
    p.add_argument("--timeout", type=float, default=60.0)
    p.set_defaults(func=cmd_run)

    p = sub.add_parser("console")
    p.add_argument("node", type=int)
    p.set_defaults(func=cmd_console)

    p = sub.add_parser("log")
    p.add_argument("node", type=int)
    p.add_argument("-n", "--lines", type=int, default=40)
    p.set_defaults(func=cmd_log)

    p = sub.add_parser("hub")
    p.add_argument("line")
    p.set_defaults(func=cmd_hub)

    args = ap.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
