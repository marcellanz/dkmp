#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Userspace Ethernet hub for QEMU nodes.

Every QEMU instance connects with `-netdev socket,connect=127.0.0.1:PORT`.
QEMU frames each Ethernet packet on that TCP stream with a 4-byte big-endian
length. The hub repeats every frame to all other ports, like the 8-port hub
of the 1999 test network.

A control socket accepts one-line commands:
    drop <percent> [udp-port]   drop that share of frames (optionally only
                                 IPv4/UDP frames to or from the given port)
    stats                       print counters
    quit
"""

import argparse
import os
import random
import selectors
import socket
import struct
import sys
import time


class Hub:
    def __init__(self, port, ctl_path, pcap_path):
        self.sel = selectors.DefaultSelector()
        self.ports = {}          # socket -> receive buffer
        self.drop_pct = 0.0
        self.drop_udp_port = None
        self.frames = 0
        self.dropped = 0
        self.pcap = None

        self.lsock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.lsock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.lsock.bind(("127.0.0.1", port))
        self.lsock.listen(16)
        self.sel.register(self.lsock, selectors.EVENT_READ, self.on_accept)

        self.csock = None
        if ctl_path:
            if os.path.exists(ctl_path):
                os.unlink(ctl_path)
            self.csock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            self.csock.bind(ctl_path)
            self.csock.listen(4)
            self.sel.register(self.csock, selectors.EVENT_READ, self.on_ctl_accept)

        if pcap_path:
            self.pcap = open(pcap_path, "wb")
            # pcap global header, LINKTYPE_ETHERNET
            self.pcap.write(struct.pack("<IHHiIII", 0xA1B2C3D4, 2, 4, 0, 0, 65535, 1))
            self.pcap.flush()

    def on_accept(self, sock):
        conn, _ = sock.accept()
        conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.ports[conn] = b""
        self.sel.register(conn, selectors.EVENT_READ, self.on_frame_data)

    def close_port(self, conn):
        self.sel.unregister(conn)
        self.ports.pop(conn, None)
        conn.close()

    def should_drop(self, frame):
        if self.drop_pct <= 0:
            return False
        if self.drop_udp_port is not None:
            # Ethernet II + IPv4 + UDP only
            if len(frame) < 42 or frame[12:14] != b"\x08\x00" or frame[23] != 17:
                return False
            ihl = (frame[14] & 0x0F) * 4
            sport, dport = struct.unpack("!HH", frame[14 + ihl:18 + ihl])
            if self.drop_udp_port not in (sport, dport):
                return False
        return random.random() * 100.0 < self.drop_pct

    def on_frame_data(self, conn):
        try:
            data = conn.recv(65536)
        except OSError:
            data = b""
        if not data:
            self.close_port(conn)
            return
        buf = self.ports[conn] + data
        while len(buf) >= 4:
            (n,) = struct.unpack("!I", buf[:4])
            if len(buf) < 4 + n:
                break
            frame = buf[4:4 + n]
            buf = buf[4 + n:]
            self.forward(conn, frame)
        self.ports[conn] = buf

    def forward(self, src, frame):
        self.frames += 1
        if self.pcap:
            now = time.time()
            self.pcap.write(struct.pack("<IIII", int(now), int((now % 1) * 1e6),
                                        len(frame), len(frame)))
            self.pcap.write(frame)
            self.pcap.flush()
        if self.should_drop(frame):
            self.dropped += 1
            return
        msg = struct.pack("!I", len(frame)) + frame
        for conn in list(self.ports):
            if conn is src:
                continue
            try:
                conn.sendall(msg)
            except OSError:
                self.close_port(conn)

    def on_ctl_accept(self, sock):
        conn, _ = sock.accept()
        self.sel.register(conn, selectors.EVENT_READ, self.on_ctl_data)

    def on_ctl_data(self, conn):
        try:
            line = conn.recv(4096).decode().strip()
        except OSError:
            line = ""
        reply = "ok"
        words = line.split()
        if not words:
            pass
        elif words[0] == "drop" and len(words) >= 2:
            self.drop_pct = float(words[1])
            self.drop_udp_port = int(words[2]) if len(words) > 2 else None
        elif words[0] == "stats":
            reply = "ports=%d frames=%d dropped=%d drop_pct=%g" % (
                len(self.ports), self.frames, self.dropped, self.drop_pct)
        elif words[0] == "quit":
            conn.sendall(b"bye\n")
            sys.exit(0)
        else:
            reply = "error: unknown command"
        try:
            conn.sendall((reply + "\n").encode())
        except OSError:
            pass
        self.sel.unregister(conn)
        conn.close()

    def run(self):
        while True:
            for key, _ in self.sel.select():
                key.data(key.fileobj)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--port", type=int, default=7700)
    ap.add_argument("--ctl", help="unix socket path for control commands")
    ap.add_argument("--pcap", help="write all frames to this pcap file")
    args = ap.parse_args()
    Hub(args.port, args.ctl, args.pcap).run()


if __name__ == "__main__":
    main()
