// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * dkm-hub.js: the Ethernet hub of the browser demo, and a decoder for the
 * packets that cross it.
 *
 * Every v86 machine hands its outgoing frames to the hub ("net0-send") and
 * the hub repeats them to all other machines ("net0-receive"), like the
 * 8-port hub of the 1999 test network. Because every frame passes through
 * here, the hub can also tell what the nodes are saying to each other:
 * hello packets of the csd (UDP 7678) and requests between ikcd's (UDP 7876).
 *
 * Works in the browser (global DkmHub) and under Node.js (module.exports).
 */
(function (root, factory) {
    "use strict";
    if (typeof module === "object" && module.exports) {
        module.exports = factory();
    } else {
        root.DkmHub = factory();
    }
})(typeof self !== "undefined" ? self : this, function () {
    "use strict";

    var CSD_PORT = 7678;
    var IKC_PORT = 7876;

    var IKC_TYPES = {
        10: "PROC_CREAT", 11: "SYSCALL", 12: "PROC_GO", 13: "SYSCALL_RET",
        14: "SIGNAL", 15: "CANCEL", 16: "EXIT", 30: "PROC_CREAT_RESP", 31: "RESP",
    };
    var OPS = { 1: "read", 2: "write", 3: "open", 4: "close", 5: "lseek", 6: "ioctl" };
    var SIGNALS = { 1: "SIGHUP", 2: "SIGINT", 3: "SIGQUIT", 9: "SIGKILL", 15: "SIGTERM",
                    18: "SIGCONT", 19: "SIGSTOP", 20: "SIGTSTP", 28: "SIGWINCH" };

    function Reader(bytes, off) {
        this.b = bytes;
        this.o = off;
        this.bad = false;
    }
    Reader.prototype.u8 = function () {
        if (this.o + 1 > this.b.length) { this.bad = true; return 0; }
        return this.b[this.o++];
    };
    Reader.prototype.u16 = function () {
        return this.u8() << 8 | this.u8();
    };
    Reader.prototype.u32 = function () {
        return (this.u16() * 65536 + this.u16()) >>> 0;
    };
    Reader.prototype.s32 = function () {
        return this.u32() | 0;
    };
    Reader.prototype.skip = function (n) {
        this.o += n;
    };
    Reader.prototype.str = function (n) {
        var s = "";
        for (var i = 0; i < n; i++) {
            var c = this.u8();
            if (this.bad) break;
            s += String.fromCharCode(c);
        }
        return s;
    };
    Reader.prototype.lstr = function () {      /* 16-bit length, then the bytes */
        return this.str(this.u16());
    };

    function ip_string(b, off) {
        return b[off] + "." + b[off + 1] + "." + b[off + 2] + "." + b[off + 3];
    }

    /* 10.0.0.N is nodeN in the demo network */
    function node_of(ip) {
        var m = /^10\.0\.0\.(\d+)$/.exec(ip);
        return m ? "node" + m[1] : ip;
    }

    function decode_csd(r, pkt) {
        var version = r.u8(), type = r.u8();
        pkt.proto = "csd";
        if (type === 1) {
            pkt.kind = "HELLO";
            pkt.node = r.str(r.u8());
            pkt.loadavg1 = parseFloat(r.str(r.u8()));
            pkt.loadavg5 = parseFloat(r.str(r.u8()));
            pkt.loadavg15 = parseFloat(r.str(r.u8()));
            pkt.active = parseInt(r.str(r.u8()), 10) || 0;
        } else if (type === 2) {
            var rt = r.u8();
            pkt.kind = ({ 1: "SET", 2: "GET", 3: "DEL", 4: "LS" })[rt] || "REQ";
            pkt.key = r.lstr();
            pkt.detail = pkt.key;
        } else if (type === 3) {
            r.u8();
            pkt.kind = "CAPEXEC";
            pkt.detail = r.lstr();
        } else {
            pkt.kind = "RESPONSE";
        }
        pkt.version = version;
        return r.bad ? null : pkt;
    }

    function decode_ikc(r, pkt) {
        var version = r.u8(), type = r.u8();
        pkt.proto = "ikc";
        pkt.version = version;
        pkt.request_id = r.u16();
        pkt.kind = IKC_TYPES[type] || ("TYPE_" + type);
        pkt.response = type >= 30;
        switch (type) {
        case 10:
            pkt.o_pid = r.s32();
            pkt.o_node = r.lstr();
            pkt.file = r.lstr();
            pkt.detail = pkt.file + " for " + pkt.o_node + " pid " + pkt.o_pid;
            break;
        case 12:
            pkt.r_pid = r.s32();
            pkt.o_pid = r.s32();
            pkt.o_node = r.lstr();
            pkt.go = r.u8();
            pkt.detail = (pkt.go ? "start" : "drop") + " pid " + pkt.r_pid;
            break;
        case 11:
            pkt.o_pid = r.s32();
            pkt.r_pid = r.s32();
            pkt.cookie = r.u32();
            pkt.op = OPS[r.u32()] || "?";
            pkt.fd = r.s32();
            pkt.flags = r.u32();
            r.skip(4 + 8 + 1);
            pkt.len = r.u16();
            if (pkt.op === "open") {
                pkt.detail = "open " + r.str(Math.min(pkt.len, 60));
            } else if (pkt.op === "write") {
                pkt.detail = "write fd " + pkt.fd + ", " + pkt.len + " bytes";
            } else {
                pkt.detail = pkt.op + " fd " + pkt.fd;
            }
            pkt.detail += " (shadow pid " + pkt.o_pid + ")";
            break;
        case 13:
            pkt.r_pid = r.s32();
            pkt.cookie = r.u32();
            var hi = r.s32(), lo = r.u32();
            pkt.ret = hi === 0 ? lo : (hi === -1 ? lo - 4294967296 : NaN);
            pkt.len = r.u16();
            pkt.detail = "result " + pkt.ret + (pkt.len ? ", " + pkt.len + " bytes" : "") +
                " (pid " + pkt.r_pid + ")";
            break;
        case 14:
            pkt.r_pid = r.s32();
            pkt.o_pid = r.s32();
            pkt.o_node = r.lstr();
            pkt.sig = r.s32();
            pkt.detail = (SIGNALS[pkt.sig] || "signal " + pkt.sig) + " to pid " + pkt.r_pid;
            break;
        case 15:
            pkt.o_pid = r.s32();
            pkt.cookie = r.u32();
            pkt.detail = "shadow pid " + pkt.o_pid;
            break;
        case 16:
            pkt.o_pid = r.s32();
            pkt.r_pid = r.s32();
            pkt.status = r.s32();
            pkt.detail = "pid " + pkt.r_pid + " exited, status " +
                ((pkt.status & 0x7f) ? "signal " + (pkt.status & 0x7f) : (pkt.status >> 8) & 0xff) +
                " (shadow pid " + pkt.o_pid + ")";
            break;
        case 30:
            pkt.r_pid = r.s32();
            pkt.detail = pkt.r_pid > 0 ? "pid " + pkt.r_pid : "error " + (-pkt.r_pid);
            break;
        case 31:
            pkt.status = r.s32();
            pkt.detail = pkt.status ? "error " + pkt.status : "ok";
            break;
        }
        return r.bad ? null : pkt;
    }

    /*
     * Decode one Ethernet frame. Returns null for everything that is not a
     * csd or ikcd datagram (ARP, IGMP, later IP fragments, ...).
     */
    function decode(frame) {
        var b = frame;
        if (b.length < 42 || b[12] !== 0x08 || b[13] !== 0x00) return null;
        var ihl = (b[14] & 0x0f) * 4;
        if (b[23] !== 17) return null;                     /* UDP */
        if (((b[20] & 0x1f) << 8 | b[21]) !== 0) return null;  /* not the first fragment */
        var udp = 14 + ihl;
        if (b.length < udp + 8 + 2) return null;
        var sport = b[udp] << 8 | b[udp + 1], dport = b[udp + 2] << 8 | b[udp + 3];
        var pkt = {
            src: node_of(ip_string(b, 26)), dst: node_of(ip_string(b, 30)),
            sport: sport, dport: dport, bytes: b.length,
            multicast: b[30] >= 224 && b[30] < 240,
        };
        var r = new Reader(b, udp + 8);
        try {
            if (dport === CSD_PORT || sport === CSD_PORT) return decode_csd(r, pkt);
            if (dport === IKC_PORT || sport === IKC_PORT) return decode_ikc(r, pkt);
        } catch (e) {
            return null;
        }
        return null;
    }

    /*
     * The hub. attach() connects one v86 emulator; listeners registered with
     * on_packet() see every decoded csd/ikcd datagram.
     */
    function Hub() {
        this.ports = [];
        this.listeners = [];
        this.drop_percent = 0;      /* share of ikcd datagrams to lose */
        this.frames = 0;
        this.dropped = 0;
    }

    Hub.prototype.attach = function (emulator, name) {
        var hub = this, port = { emulator: emulator, name: name };
        this.ports.push(port);
        emulator.add_listener("net0-send", function (frame) {
            hub.forward(port, frame);
        });
        return port;
    };

    Hub.prototype.on_packet = function (fn) {
        this.listeners.push(fn);
    };

    Hub.prototype.forward = function (from, frame) {
        var pkt = decode(frame), i;
        this.frames++;
        if (pkt) {
            pkt.lost = pkt.proto === "ikc" && this.drop_percent > 0 &&
                Math.random() * 100 < this.drop_percent;
            for (i = 0; i < this.listeners.length; i++) {
                try { this.listeners[i](pkt); } catch (e) { /* a listener must not stop the network */ }
            }
            if (pkt.lost) {
                this.dropped++;
                return;
            }
        }
        for (i = 0; i < this.ports.length; i++) {
            if (this.ports[i] !== from) {
                this.ports[i].emulator.bus.send("net0-receive", frame);
            }
        }
    };

    return { Hub: Hub, decode: decode, CSD_PORT: CSD_PORT, IKC_PORT: IKC_PORT };
});
