// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * dkm-hub.js: the Ethernet hub of the browser demo, and a decoder for the
 * packets that cross it.
 *
 * Every v86 machine hands its outgoing frames to the hub ("net0-send") and
 * the hub repeats them to all other machines ("net0-receive"), like the
 * 8-port hub of the 1999 test network. Because every frame passes through
 * here, the hub can also tell what the nodes are saying to each other:
 *
 *   UDP 7678  csd: hello packets, database and capability requests
 *   UDP 7876  ikcd: requests between the kernels, and their responses
 *   UDP 7877  ikcd -m: the state of its queues, twice a second
 *
 * A decoded packet carries pkt.fields, the fields in wire order with their
 * sizes, so it can be drawn the way the thesis draws packet formats. The
 * hub also keeps book on requests that have not been answered yet.
 *
 * The page is a small machine on this network, too: 10.0.0.254, which can
 * set a value in the csd of a node (Hub.csd_set), as csm does.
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
    var STATS_PORT = 7877;

    var IKC_TYPES = {
        10: "PROC_CREAT_REQ", 11: "SYSCALL_REQ", 12: "PROC_GO_REQ", 13: "SYSCALL_RET_REQ",
        14: "SIGNAL_REQ", 15: "CANCEL_REQ", 16: "EXIT_REQ", 30: "PROC_CREAT_RESP", 31: "RESP",
        40: "STATS",
    };
    var CS_TYPES = { 1: "CS_HELLO", 2: "CS_REQ", 3: "CS_CAP" };
    var CS_REQS = { 1: "CS_SET", 2: "CS_GET", 3: "CS_DEL", 4: "CS_LS", 6: "CS_CAPEXEC" };
    var OPS = { 1: "read", 2: "write", 3: "open", 4: "close", 5: "lseek", 6: "ioctl" };
    var SIGNALS = { 1: "SIGHUP", 2: "SIGINT", 3: "SIGQUIT", 9: "SIGKILL", 15: "SIGTERM",
                    18: "SIGCONT", 19: "SIGSTOP", 20: "SIGTSTP", 28: "SIGWINCH" };

    /*
     * Reads the payload field by field and remembers each field: name,
     * size in bytes, and the value as it should be shown.
     */
    function Reader(bytes, off) {
        this.b = bytes;
        this.o = off;
        this.bad = false;
        this.fields = [];
    }
    Reader.prototype.raw8 = function () {
        if (this.o + 1 > this.b.length) { this.bad = true; return 0; }
        return this.b[this.o++];
    };
    Reader.prototype.add = function (name, bytes, value, kind) {
        this.fields.push({ name: name, bytes: bytes, value: String(value), kind: kind || "field" });
        return value;
    };
    Reader.prototype.u8 = function (name, show) {
        var v = this.raw8();
        if (name) this.add(name, 1, show ? show(v) : v);
        return v;
    };
    Reader.prototype.u16 = function (name, show) {
        var v = this.raw8() << 8 | this.raw8();
        if (name) this.add(name, 2, show ? show(v) : v);
        return v;
    };
    Reader.prototype.u32 = function (name, show) {
        var v = ((this.raw8() << 24 | this.raw8() << 16 | this.raw8() << 8 | this.raw8()) >>> 0);
        if (name) this.add(name, 4, show ? show(v) : v);
        return v;
    };
    Reader.prototype.s32 = function (name, show) {
        var v = this.u32() | 0;
        if (name) this.add(name, 4, show ? show(v) : v);
        return v;
    };
    Reader.prototype.s64 = function (name) {
        var hi = this.u32() | 0, lo = this.u32();
        var v = hi === 0 ? lo : (hi === -1 ? lo - 4294967296 : hi * 4294967296 + lo);
        if (name) this.add(name, 8, v);
        return v;
    };
    Reader.prototype.text = function (n) {
        var s = "";
        for (var i = 0; i < n; i++) {
            var c = this.raw8();
            if (this.bad) break;
            s += c >= 32 && c < 127 ? String.fromCharCode(c) : (c === 10 ? "⏎" : "·");
        }
        return s;
    };
    /* a length (16 bit, or 8 bit in hello packets) followed by that many bytes */
    Reader.prototype.block = function (name, lenbytes, kind) {
        var n = lenbytes === 1 ? this.raw8() : (this.raw8() << 8 | this.raw8());
        this.add(lenbytes === 1 ? "n" : name + " len", lenbytes, n, "len");
        var s = this.text(Math.min(n, 400));
        if (n > 400) this.o += n - 400;
        if (this.o > this.b.length) this.bad = true;
        this.add(name, n, n > 400 ? s + "…" : s, kind || "data");
        return s;
    };

    function ip_string(b, off) {
        return b[off] + "." + b[off + 1] + "." + b[off + 2] + "." + b[off + 3];
    }

    /* the page's own addresses */
    var PAGE_MAC = [0x00, 0x22, 0x15, 0x00, 0x00, 0xfe], PAGE_IP = [10, 0, 0, 254];

    /* 10.0.0.N is nodeN in the demo network */
    function node_of(ip) {
        var m = /^10\.0\.0\.(\d+)$/.exec(ip);
        if (m && m[1] === "254") return "this page";
        return m ? "node" + m[1] : ip;
    }

    function decode_csd(r, pkt) {
        pkt.proto = "csd";
        pkt.version = r.u8("ver");
        var type = r.u8("type", function (v) { return CS_TYPES[v] || (v === 3 ? "CS_WDATA" : v === 4 ? "CS_NDATA" : v); });
        if (pkt.dport !== CSD_PORT) {
            /* a response: type is CS_RESP_WDATA (3) or CS_RESP_NDATA (4) */
            pkt.kind = type === 3 ? "CS_WDATA" : "CS_NDATA";
            r.fields[1].value = pkt.kind;
            pkt.response = true;
            var err = r.u8("errno", function (v) { return v === 1 ? "1 ok" : v + " error"; });
            if (type === 3) pkt.detail = r.block("data", 2);
            else pkt.detail = err === 1 ? "ok" : "error";
        } else if (type === 1) {
            pkt.kind = "CS_HELLO";
            pkt.node = r.block("node", 1);
            pkt.loadavg1 = parseFloat(r.block("avg1", 1));
            pkt.loadavg5 = parseFloat(r.block("avg5", 1));
            pkt.loadavg15 = parseFloat(r.block("avg15", 1));
            pkt.active = parseInt(r.block("active", 1), 10) || 0;
            pkt.detail = "load " + pkt.loadavg1 + " " + pkt.loadavg5 + " " + pkt.loadavg15 +
                ", " + pkt.active + " runnable";
        } else if (type === 2) {
            var rt = r.u8("request", function (v) { return CS_REQS[v] || v; });
            pkt.kind = CS_REQS[rt] || "CS_REQ";
            pkt.key = r.block("key", 2);
            pkt.detail = pkt.key;
            if (rt === 1) pkt.detail += " = " + r.block("value", 2);
        } else if (type === 3) {
            r.u8("request", function (v) { return CS_REQS[v] || v; });
            pkt.kind = "CS_CAPEXEC";
            pkt.detail = r.block("requirements", 2);
        } else {
            return null;
        }
        return pkt;
    }

    function wait_status(st) {
        return (st & 0x7f) ? "signal " + (st & 0x7f) : "exit " + ((st >> 8) & 0xff);
    }

    function decode_ikc(r, pkt) {
        pkt.proto = "ikc";
        pkt.version = r.u8("ver");
        var type = r.u8("type", function (v) { return v + " " + (IKC_TYPES[v] || "?"); });
        pkt.request_id = r.u16("req id", function (v) { return "thread " + (v >> 10) + ", seq " + (v & 1023); });
        pkt.thread = pkt.request_id >> 10;
        pkt.seq = pkt.request_id & 1023;
        pkt.kind = IKC_TYPES[type] || ("TYPE_" + type);
        pkt.response = type >= 30;
        switch (type) {
        case 10:
            pkt.o_pid = r.s32("o_pid");
            pkt.o_node = r.block("o_node", 2, "field");
            pkt.file = r.block("file name", 2, "field");
            r.u32("argc"); r.u32("envc"); r.u32("uid"); r.u32("gid");
            r.u32("umask", function (v) { return "0" + v.toString(8); });
            r.s32("nice");
            r.u32("fd mask", function (v) { return "0x" + v.toString(16); });
            r.s64("ignored"); r.s64("blocked");
            r.block("argv, envp", 2);
            pkt.detail = pkt.file + " for " + pkt.o_node + " pid " + pkt.o_pid;
            break;
        case 12:
            pkt.r_pid = r.s32("r_pid");
            pkt.o_pid = r.s32("o_pid");
            pkt.o_node = r.block("o_node", 2, "field");
            pkt.go = r.u8("go", function (v) { return v ? "1 start" : "0 drop"; });
            pkt.detail = (pkt.go ? "start" : "drop") + " pid " + pkt.r_pid;
            break;
        case 11:
            pkt.o_pid = r.s32("o_pid");
            pkt.r_pid = r.s32("r_pid");
            pkt.cookie = r.u32("cookie");
            pkt.op = OPS[r.u32("op", function (v) { return v + " " + (OPS[v] || "?"); })] || "?";
            pkt.fd = r.s32("fd");
            pkt.flags = r.u32("flags", function (v) { return "0x" + v.toString(16); });
            r.u32("mode", function (v) { return "0" + v.toString(8); });
            pkt.arg = r.s64("arg");
            r.u8("noreply");
            var data = r.block("data", 2);
            pkt.len = r.fields[r.fields.length - 1].bytes;
            if (pkt.op === "open") pkt.detail = "open " + data;
            else if (pkt.op === "write") pkt.detail = "write fd " + pkt.fd + ", " + pkt.len + " bytes";
            else if (pkt.op === "read") pkt.detail = "read fd " + pkt.fd + ", up to " + pkt.arg + " bytes";
            else pkt.detail = pkt.op + " fd " + pkt.fd;
            pkt.detail += " (shadow pid " + pkt.o_pid + ")";
            break;
        case 13:
            pkt.r_pid = r.s32("r_pid");
            pkt.cookie = r.u32("cookie");
            pkt.ret = r.s64("result");
            r.block("data", 2);
            pkt.len = r.fields[r.fields.length - 1].bytes;
            pkt.detail = "result " + pkt.ret + (pkt.len ? ", " + pkt.len + " bytes" : "") +
                " (pid " + pkt.r_pid + ")";
            break;
        case 14:
            pkt.r_pid = r.s32("r_pid");
            pkt.o_pid = r.s32("o_pid");
            pkt.o_node = r.block("o_node", 2, "field");
            pkt.sig = r.s32("signal", function (v) { return v + " " + (SIGNALS[v] || ""); });
            pkt.detail = (SIGNALS[pkt.sig] || "signal " + pkt.sig) + " to pid " + pkt.r_pid;
            break;
        case 15:
            pkt.o_pid = r.s32("o_pid");
            pkt.cookie = r.u32("cookie");
            pkt.detail = "operation " + pkt.cookie + " of shadow pid " + pkt.o_pid;
            break;
        case 16:
            pkt.o_pid = r.s32("o_pid");
            pkt.r_pid = r.s32("r_pid");
            pkt.status = r.s32("wait status", function (v) { return v + " (" + wait_status(v) + ")"; });
            pkt.detail = "pid " + pkt.r_pid + ": " + wait_status(pkt.status) +
                " (shadow pid " + pkt.o_pid + ")";
            break;
        case 30:
            pkt.r_pid = r.s32("r_pid");
            pkt.detail = pkt.r_pid > 0 ? "pid " + pkt.r_pid : "error " + (-pkt.r_pid);
            break;
        case 31:
            pkt.status = r.s32("status");
            pkt.detail = pkt.status ? "error " + pkt.status : "ok";
            break;
        default:
            return null;
        }
        return pkt;
    }

    /* the queue report of an ikcd started with -m */
    function decode_stats(r, pkt) {
        var i, n;
        pkt.proto = "stats";
        pkt.kind = "STATS";
        r.u8(); r.u8(); r.u16();
        n = r.u16();
        pkt.node = r.text(n);
        pkt.out = [];
        n = r.u8();
        for (i = 0; i < n; i++)
            pkt.out.push({ len: r.u16(), peak: r.u16(), busy: r.u8() });
        pkt.inq = { len: r.u16(), peak: r.u16(), busy: r.u8(), workers: r.u8() };
        pkt.repeats = r.u32();
        pkt.sent = r.u32();
        pkt.received = r.u32();
        pkt.kernel_pending = r.u16();
        pkt.config = { out: r.u8(), repeat: r.u16(), room: r.u16() };
        pkt.config["in"] = pkt.inq.workers;
        pkt.refused = r.u32();
        return pkt;
    }

    /*
     * Decode one Ethernet frame. Returns null for everything that is not a
     * DKM datagram (ARP, IGMP, later IP fragments, ...).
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
            sport: sport, dport: dport, bytes: (b[udp + 4] << 8 | b[udp + 5]) - 8,
            multicast: b[30] >= 224 && b[30] < 240,
            fragmented: (b[20] & 0x20) !== 0,
        };
        if (pkt.multicast) pkt.dst = "all nodes";
        var r = new Reader(b, udp + 8), out = null;
        try {
            if (dport === STATS_PORT) out = decode_stats(r, pkt);
            else if (dport === CSD_PORT || sport === CSD_PORT) out = decode_csd(r, pkt);
            else if (dport === IKC_PORT || sport === IKC_PORT) out = decode_ikc(r, pkt);
        } catch (e) {
            return null;
        }
        /* a datagram that continues in further frames is cut short here */
        if (!out || (r.bad && !pkt.fragmented)) return null;
        out.fields = r.fields;
        return out;
    }

    /*
     * The hub. attach() connects one v86 emulator; listeners registered with
     * on_packet() see every decoded datagram.
     */
    function Hub() {
        this.ports = [];
        this.listeners = [];
        this.drop_percent = 0;      /* share of ikcd datagrams to lose */
        this.frames = 0;
        this.dropped = 0;
        this.waiting = {};          /* "node1:2049" -> request without a response yet */
    }

    Hub.prototype.attach = function (emulator, name) {
        var hub = this, port = { emulator: emulator, name: name, sent: 0 };
        this.ports.push(port);
        emulator.add_listener("net0-send", function (frame) {
            hub.forward(port, frame);
        });
        return port;
    };

    /* unplug a machine; the frames it still sends go nowhere */
    Hub.prototype.detach = function (port) {
        var i = this.ports.indexOf(port);
        port.down = true;
        if (i >= 0) this.ports.splice(i, 1);
    };

    function put16(list, v) {
        list.push(v >> 8 & 255, v & 255);
    }

    /* a request of the page to the csd of node n: set key to value */
    function csd_set_frame(n, key, value) {
        var data = [2, 2, 1], ip = [], i, sum = 0;      /* version, CS_REQ, CS_SET */
        [key, value].forEach(function (s) {
            put16(data, s.length);
            for (i = 0; i < s.length; i++) data.push(s.charCodeAt(i));
        });
        ip.push(0x45, 0);
        put16(ip, 28 + data.length);
        ip.push(0, 0, 0x40, 0, 64, 17, 0, 0);
        ip = ip.concat(PAGE_IP, [10, 0, 0, n]);
        for (i = 0; i < 20; i += 2) sum += ip[i] << 8 | ip[i + 1];
        while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
        ip[10] = ~sum >> 8 & 255;
        ip[11] = ~sum & 255;
        put16(ip, CSD_PORT + 10000);
        put16(ip, CSD_PORT);
        put16(ip, 8 + data.length);
        put16(ip, 0);                                   /* no UDP checksum */
        /* to the broadcast address: whoever has the IP address takes it */
        return new Uint8Array([255, 255, 255, 255, 255, 255].concat(PAGE_MAC, [8, 0], ip, data));
    }

    Hub.prototype.csd_set = function (n, key, value) {
        this.forward(null, csd_set_frame(n, key, value));
    };

    /* the page's part in ARP, so that the csd's can answer it */
    Hub.prototype.answer_arp = function (from, b) {
        var i, reply;
        if (!from || b.length < 42 || b[12] !== 8 || b[13] !== 6 || b[21] !== 1) return;
        for (i = 0; i < 4; i++) if (b[38 + i] !== PAGE_IP[i]) return;
        reply = Array.prototype.slice.call(b, 6, 12).concat(PAGE_MAC, [8, 6, 0, 1, 8, 0, 6, 4, 0, 2],
            PAGE_MAC, PAGE_IP, Array.prototype.slice.call(b, 22, 32));
        while (reply.length < 60) reply.push(0);
        from.emulator.bus.send("net0-receive", new Uint8Array(reply));
    };

    Hub.prototype.on_packet = function (fn) {
        this.listeners.push(fn);
    };

    /*
     * Requests seen on the wire that no response has been seen for. A
     * request that comes by again is a repetition.
     */
    Hub.prototype.track = function (pkt, now) {
        var key, w;
        if (!pkt.response) {
            key = pkt.src + ":" + pkt.request_id;
            w = this.waiting[key];
            if (w && w.kind === pkt.kind) {
                w.repeats++;
                pkt.repeat = w.repeats;
            } else {
                this.waiting[key] = { node: pkt.src, to: pkt.dst, thread: pkt.thread, kind: pkt.kind,
                                      since: now, repeats: 0, request: pkt };
            }
        } else if (!pkt.lost) {
            key = pkt.dst + ":" + pkt.request_id;
            w = this.waiting[key];
            if (w) {
                pkt.rtt = now - w.since;
                pkt.request = w.request;        /* what this is the response to */
                delete this.waiting[key];
            }
        }
    };

    /* the unanswered requests of one node, by worker thread (1..) */
    Hub.prototype.waiting_of = function (node) {
        var out = {}, key;
        for (key in this.waiting)
            if (this.waiting[key].node === node) out[this.waiting[key].thread] = this.waiting[key];
        return out;
    };

    Hub.prototype.forward = function (from, frame) {
        var pkt, i;
        var now = typeof performance !== "undefined" ? performance.now() : Date.now();
        if (from && from.down) return;      /* a crashed machine says nothing */
        pkt = decode(frame);
        this.frames++;
        if (from) from.sent++;       /* frames this machine has put on its cable */
        this.answer_arp(from, frame);
        if (pkt) {
            pkt.lost = pkt.proto === "ikc" && this.drop_percent > 0 &&
                Math.random() * 100 < this.drop_percent;
            if (pkt.proto === "ikc") this.track(pkt, now);
            for (i = 0; i < this.listeners.length; i++) {
                try { this.listeners[i](pkt); } catch (e) { /* a listener must not stop the network */ }
            }
            if (pkt.lost) {
                this.dropped++;
                return;
            }
        }
        for (i = 0; i < this.ports.length; i++) {
            if (this.ports[i] !== from && !this.ports[i].down) {
                this.ports[i].emulator.bus.send("net0-receive", frame);
            }
        }
    };

    return { Hub: Hub, decode: decode, CSD_PORT: CSD_PORT, IKC_PORT: IKC_PORT, STATS_PORT: STATS_PORT };
});
