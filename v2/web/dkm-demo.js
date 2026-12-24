// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * dkm-demo.js: the browser demo. Five v86 machines boot the DKM kernel,
 * dkm-hub.js connects their network cards, and this file shows what goes
 * over the wire: the load of each node, the queues inside each ikcd, every
 * request between the kernels, and one packet at a time field by field.
 */
(function () {
    "use strict";

    var NODES = 5;
    var LOAD_SCALE = 2;         /* the load meter is full at this one-minute load */
    var MAX_LOG_ROWS = 300;
    var SLOTS = 8;              /* queue slots drawn; more is written as a number */
    var LOSS = [0, 0.5, 1, 2, 3, 5, 7.5, 10, 15, 20, 25, 30];       /* percent, the steps of the slider */
    var QUEUES = { out: 3, "in": 3, repeat: 1000, room: 0 };        /* IKC_CONFIG_DEFAULT in ikc.h */
    var SVG = "http://www.w3.org/2000/svg";

    if (location.protocol === "file:") {
        document.getElementById("file-notice").hidden = false;
        return;
    }

    var hub = new DkmHub.Hub();
    var t0 = performance.now();
    var nodes = [];
    /*
     * Programs running away from home, by shadow task: "node1:57" ->
     * { origin, remote, orphan }. An orphan's remote node has crashed.
     */
    var tasks = {};
    var ended = {};             /* the last program each shadow task had: "node1:57" -> "node2:61" */
    var selected_row = null;    /* the line of the list whose packet is held in the flow */

    function el(tag, attrs, text) {
        var e = document.createElement(tag);
        for (var k in attrs || {}) e.setAttribute(k, attrs[k]);
        if (text !== undefined) e.textContent = text;
        return e;
    }

    function svg(tag, attrs, text) {
        var e = document.createElementNS(SVG, tag);
        for (var k in attrs || {}) e.setAttribute(k, attrs[k]);
        if (text !== undefined) e.textContent = text;
        return e;
    }

    function node_by_name(name) {
        var m = /^node(\d+)$/.exec(name || "");
        return m ? nodes[m[1] - 1] : null;
    }

    function seconds() {
        return ((performance.now() - t0) / 1000).toFixed(1);
    }

    /*
     * Node cards and terminals
     */

    function make_slots(parent) {
        var box = el("div", { "class": "slots" }), slots = [];
        for (var i = 0; i < SLOTS; i++) {
            slots.push(el("span", { "class": "slot" }));
            box.appendChild(slots[i]);
        }
        parent.appendChild(box);
        return slots;
    }

    function queue_row(parent, label) {
        var row = el("div", { "class": "qrow" });
        row.appendChild(el("span", { "class": "what" }, label));
        var q = { slots: make_slots(row), state: el("span", { "class": "qstate" }, "idle") };
        row.appendChild(q.state);
        parent.appendChild(row);
        return q;
    }

    /* the number of outgoing queues can be changed */
    function set_out_queues(node, n) {
        while (node.q_out.length > n) {
            node.q_out.pop();
            node.q_out_box.lastChild.remove();
        }
        while (node.q_out.length < n)
            node.q_out.push(queue_row(node.q_out_box, "pending_out #" + (node.q_out.length + 1)));
    }

    function make_queues(node) {
        var box = el("div", { style: "--c:" + node.colour });
        var head = el("div", { "class": "qnode-head" });
        head.appendChild(el("span", { "class": "swatch" }));
        head.appendChild(el("span", {}, node.name));
        node.badge = el("span", { "class": "badge" }, "no report yet");
        head.appendChild(node.badge);
        box.appendChild(head);
        node.q_kernel = queue_row(box, "kernel requests");
        node.q_out_box = el("div");
        box.appendChild(node.q_out_box);
        node.q_out = [];
        set_out_queues(node, QUEUES.out);
        node.q_in = queue_row(box, "pending_in");
        node.q_totals = el("div", { "class": "qtotals" }, "");
        box.appendChild(node.q_totals);
        document.getElementById("queues").appendChild(box);
    }

    /* power on: a new machine, plugged into the hub */
    function boot(node) {
        node.settled = false;       /* its csd has not been told the queue settings */
        node.emu = new V86({
            wasm_path: "vendor/v86/v86.wasm",
            bios: { url: "vendor/bios/seabios.bin" },
            vga_bios: { url: "vendor/bios/vgabios.bin" },
            bzimage: { url: "images/bzImage" },
            initrd: { url: "images/initramfs.cpio.gz" },
            /* dkm.monitor: the ikcd reports its queues to the network */
            cmdline: "console=ttyS0 dkm.monitor dkm.node=" + node.id,
            /* v86 loads the initrd at the 64 MB mark, so the guest needs more than that */
            memory_size: 96 * 1024 * 1024,
            autostart: true,
            disable_keyboard: true,
            disable_mouse: true,
            disable_speaker: true,
        });
        /*
         * A network card keeps its address when the machine is restarted.
         * v86 draws a new one at every boot, and the other nodes would go on
         * sending to the old one until their ARP entry expired.
         */
        var emu = node.emu;
        emu.add_listener("emulator-loaded", function () {
            var nic = emu.v86.cpu.devices.net, mac = [0x00, 0x22, 0x15, 0x00, 0x00, node.id];
            for (var i = 0; i < 6; i++) {
                nic.mac[i] = mac[i];
                nic.memory[i << 1] = nic.memory[i << 1 | 1] = mac[i];
            }
        });
        var tail = "";
        node.emu.add_listener("serial0-output-byte", function (byte) {
            node.pending.push(byte);
            node.text = (node.text + String.fromCharCode(byte)).slice(-20000);
            if (!node.ready) {
                tail = (tail + String.fromCharCode(byte)).slice(-40);
                if (tail.indexOf("ready") >= 0) {
                    node.ready = true;
                    tail = "";
                    node.state.textContent = "up";
                    if (node.id === 1) enable_controls();
                }
            }
        });
        node.port = hub.attach(node.emu, node.name);
    }

    function make_node(i) {
        var name = "node" + i;
        var colour = "var(--node-" + i + ")";
        var node = { id: i, name: name, colour: colour, ready: false, last_hello: 0, pending: [], text: "", talk: 0,
                     stats: null, sent_total: 0 };

        var card = el("div", { "class": "card", style: "--c:" + colour });
        var head = el("div", { "class": "node-name" });
        head.appendChild(el("span", { "class": "swatch" }));
        head.appendChild(el("span", {}, name + " · 10.0.0." + i));
        node.state = el("span", { "class": "node-state" }, "booting");
        head.appendChild(node.state);
        node.crash = el("button", { type: "button", "class": "crash",
                                    title: "stop this machine dead, as if the power had failed" }, "crash");
        node.crash.addEventListener("click", function () {
            crash_or_restart(node);
        });
        head.appendChild(node.crash);
        card.appendChild(head);
        node.card = card;

        var figure = el("div", { "class": "figure" });
        node.value = el("span", { "class": "value" }, "–");
        figure.appendChild(node.value);
        figure.appendChild(el("span", { "class": "unit" }, "load, last minute"));
        card.appendChild(figure);

        node.meter = el("div", { "class": "meter", role: "meter", "aria-valuemin": "0",
                                 "aria-valuemax": String(LOAD_SCALE), "aria-label": name + " load" });
        node.fill = el("div");
        node.meter.appendChild(node.fill);
        card.appendChild(node.meter);

        var facts = el("div", { "class": "facts" });
        function fact(label) {
            var s = el("span"), b = el("b", {}, "0");
            s.appendChild(b);
            s.appendChild(document.createTextNode(" " + label));
            facts.appendChild(s);
            return b;
        }
        node.runnable = fact("runnable now");
        node.hosted = fact("run here for others");
        node.shadows = fact("shadow tasks");
        node.orphans = el("span", { "class": "orphans" }, "");
        facts.appendChild(node.orphans);
        card.appendChild(facts);
        document.getElementById("cluster").appendChild(card);

        make_queues(node);

        /* the same in one row, for when the cards are out of sight */
        node.mini = el("div", { style: "--c:" + colour });
        node.mini.appendChild(el("span", { "class": "swatch" }));
        node.mini.appendChild(el("span", {}, name));
        node.mini_value = el("b", {}, "–");
        node.mini.appendChild(node.mini_value);
        var mini_meter = el("div", { "class": "meter", "aria-hidden": "true" });
        node.mini_fill = el("div");
        mini_meter.appendChild(node.mini_fill);
        node.mini.appendChild(mini_meter);
        node.mini_jobs = el("span", { "class": "jobs", title: "programs it runs for other nodes" }, "+0");
        node.mini.appendChild(node.mini_jobs);
        document.getElementById("loads").appendChild(node.mini);

        var tcard = el("div", { "class": "card term-card", style: "--c:" + colour });
        var thead = el("div", { "class": "term-head" });
        thead.appendChild(el("span", { "class": "swatch" }));
        thead.appendChild(el("span", {}, name));
        thead.appendChild(el("span", { "class": "hint" }, "serial console; click and type"));
        tcard.appendChild(thead);
        var tdiv = el("div", { "class": "term" });
        tcard.appendChild(tdiv);
        document.getElementById("terminals").appendChild(tcard);

        node.term = new Terminal({
            cols: 80, rows: 15, fontSize: 12, cursorBlink: true, scrollback: 2000,
            fontFamily: "ui-monospace, SFMono-Regular, Menlo, Consolas, monospace",
            theme: { background: "#050607", foreground: "#e6e6e6" },
        });
        node.term.open(tdiv);
        node.term.onData(function (data) {
            if (!node.down) node.emu.serial0_send(data);
        });

        boot(node);
        return node;
    }

    /*
     * Crash: the machine stops between two instructions and its network
     * cable goes dead. Nothing is shut down and nobody is told; the other
     * nodes find out the way they would in reality, by not hearing from it.
     * Restart is a cold boot of a new machine: the node comes back with
     * nothing of what it ran.
     */
    function crash_or_restart(node) {
        if (!node.down) {
            node.down = true;
            node.sent_total += node.port.sent;
            hub.detach(node.port);
            node.emu.destroy();
            lose_tasks(node);
            node.ready = false;
            node.stats = null;
            node.state.textContent = "crashed";
            node.state.className = "node-state down";
            node.card.classList.add("down");
            node.load = 0;
            node.value.textContent = "–";
            node.fill.style.width = node.mini_fill.style.width = "0";
            node.mini.className = "down";
            node.mini_value.textContent = "crashed";
            node.runnable.textContent = "–";
            node.badge.className = "badge jam";
            node.badge.textContent = "\u2715 crashed";
            node.crash.textContent = "restart";
            node.term.write("\r\n\x1b[31m*** " + node.name + " crashed ***\x1b[0m\r\n");
        } else {
            node.down = false;
            node.last_hello = 0;
            node.state.textContent = "booting";
            node.state.className = "node-state";
            node.card.classList.remove("down");
            node.mini.className = "";
            node.mini_value.textContent = "–";
            node.badge.className = "badge";
            node.badge.textContent = "no report yet";
            node.crash.textContent = "crash";
            boot(node);
        }
    }

    /* terminal output is written once per frame, not once per byte */
    function flush_terminals() {
        for (var i = 0; i < nodes.length; i++) {
            if (nodes[i].pending.length) {
                nodes[i].term.write(new Uint8Array(nodes[i].pending));
                nodes[i].pending = [];
            }
        }
    }

    /*
     * Queues. The numbers come from the ikcd itself (STATS packets); which
     * request a worker is waiting on, and how often it has repeated it, is
     * what the hub has seen on the wire.
     */

    function paint_slots(slots, len, peak, room) {
        for (var i = 0; i < slots.length; i++) {
            slots[i].className = "slot" + (i < len ? " full" : (i < peak ? " peak" : "")) +
                (room && i >= room ? " none" : "");
        }
    }

    function show_queues(node) {
        var st = node.stats, waiting = hub.waiting_of(node.name);
        var now = performance.now(), worst = 0, repeating = false, i, w, text;
        if (!st || node.down) return;

        paint_slots(node.q_kernel.slots, st.kernel_pending, st.kernel_pending);
        node.q_kernel.state.textContent = st.kernel_pending
            ? st.kernel_pending + " task" + (st.kernel_pending > 1 ? "s" : "") + " asleep, waiting for an answer"
            : "none waiting";

        set_out_queues(node, st.out.length);
        for (i = 0; i < st.out.length; i++) {
            paint_slots(node.q_out[i].slots, st.out[i].len, st.out[i].peak);
            worst = Math.max(worst, st.out[i].peak);
            w = waiting[i + 1];
            node.q_out[i].state.textContent = "";
            if (w) {
                text = "\u2192 " + w.to + " " + w.kind + ", " +
                    ((now - w.since) / 1000).toFixed(1) + " s unanswered";
                node.q_out[i].state.appendChild(document.createTextNode(text));
                if (w.repeats) {
                    repeating = true;
                    node.q_out[i].state.appendChild(
                        el("span", { "class": "rep" }, " ↻ repeated " + w.repeats + "×"));
                }
            } else {
                text = st.out[i].busy ? "worker busy" : "worker idle";
                if (i >= st.config.out) text = "is being emptied";
                if (st.out[i].len > SLOTS) text += ", " + st.out[i].len + " waiting";
                node.q_out[i].state.textContent = text;
            }
        }

        paint_slots(node.q_in.slots, st.inq.len, st.inq.peak, st.config.room);
        worst = Math.max(worst, st.inq.peak);
        node.q_in.state.textContent = st.inq.busy + " of " + st.inq.workers + " workers busy";

        node.q_totals.textContent = st.sent + " requests sent, " + st.received + " carried out for others, " +
            st.repeats + " repeated" + (st.refused ? ", " + st.refused + " found pending_in full" : "");

        if (repeating || worst >= 4) {
            node.badge.className = "badge jam";
            node.badge.textContent = "⚠ congested: " +
                (repeating ? "a worker repeats a lost request" : worst + " requests queued");
        } else if (worst >= 2 || st.kernel_pending >= 2) {
            node.badge.className = "badge busy";
            node.badge.textContent = "▲ busy: requests are queueing";
        } else {
            node.badge.className = "badge";
            node.badge.textContent = "✓ flowing";
        }
    }

    /*
     * The settings of the queues. The page puts them into the csd of each
     * node over the network, so it does not matter what the consoles are
     * busy with; the ikcd's fetch them from there and report what they use.
     * A node that was restarted has forgotten them and is told again.
     */

    var wanted = Object.assign({}, QUEUES);
    var KEYS = Object.keys(QUEUES);

    function same_settings(a, b) {
        return KEYS.every(function (k) { return a[k] === b[k]; });
    }

    function settle(node) {
        var now = performance.now();
        if (node.settled) return;
        if (same_settings(node.stats.config, wanted)) {
            node.settled = true;
        } else if (!node.told || now - node.told > 2000) {
            node.told = now;
            hub.csd_set(node.id, ".config.ikcd",
                        KEYS.map(function (k) { return k + "=" + wanted[k]; }).join(" "));
        }
    }

    function show_settings() {
        var missing = nodes.filter(function (n) { return !n.down && !n.settled; });
        document.getElementById("queue-defaults").disabled = same_settings(wanted, QUEUES);
        document.getElementById("queue-state").textContent = missing.length
            ? "not yet in use on " + missing.map(function (n) { return n.name; }).join(", ") : "in use on every node";
    }

    function set_queues(settings) {
        KEYS.forEach(function (k) {
            wanted[k] = settings[k];
            document.querySelector('[data-setting="' + k + '"]').value = settings[k];
        });
        nodes.forEach(function (n) {
            n.settled = false;
            n.told = 0;
        });
        show_settings();
    }

    /*
     * The packets lost on purpose
     */
    function set_loss(percent) {
        var i = 0, out = document.getElementById("loss-value"), slider = document.getElementById("loss");
        while (i < LOSS.length - 1 && LOSS[i] < percent) i++;
        hub.drop_percent = LOSS[i];
        slider.value = i;
        out.textContent = LOSS[i] + " %";
        out.className = LOSS[i] ? "on" : "";
        slider.setAttribute("aria-valuetext", LOSS[i] + " percent");
    }

    /*
     * The wire: nodes on top, the hub below, one cable each.
     */

    var wire = document.getElementById("wire");
    var HUB = { x: 450, y: 118 };
    var dots = [];
    var hub_label = null, hub_label_time = 0;
    var rate_labels = [], rate_total = null;

    function node_xy(i) {
        return { x: 90 + (i - 1) * 180, y: 46 };
    }

    function draw_wire() {
        for (var i = 1; i <= NODES; i++) {
            var p = node_xy(i);
            wire.appendChild(svg("path", { "class": "cable",
                d: "M" + p.x + " " + p.y + " L" + HUB.x + " " + (HUB.y - 12) }));
        }
        /* next to each cable: what that node sends, in packets per second */
        for (i = 1; i <= NODES; i++) {
            p = node_xy(i);
            rate_labels.push(svg("text", { x: p.x + (i <= (NODES + 1) / 2 ? -8 : 8), y: p.y + 16,
                                           "text-anchor": i <= (NODES + 1) / 2 ? "end" : "start",
                                           "class": "dim rate" }, ""));
            wire.appendChild(rate_labels[i - 1]);
        }
        rate_total = svg("text", { x: HUB.x - 44, y: HUB.y + 6, "text-anchor": "end", "class": "dim rate" }, "");
        wire.appendChild(rate_total);
        for (i = 1; i <= NODES; i++) {
            p = node_xy(i);
            wire.appendChild(svg("rect", { "class": "box", x: p.x - 52, y: p.y - 34, width: 104,
                                           height: 34, rx: 6 }));
            wire.appendChild(svg("rect", { x: p.x - 42, y: p.y - 23, width: 12, height: 12, rx: 3,
                                           fill: "var(--node-" + i + ")" }));
            wire.appendChild(svg("text", { x: p.x - 22, y: p.y - 12 }, "node" + i));
        }
        wire.appendChild(svg("rect", { "class": "box", x: HUB.x - 34, y: HUB.y - 12, width: 68,
                                       height: 26, rx: 6 }));
        wire.appendChild(svg("text", { x: HUB.x, y: HUB.y + 6, "text-anchor": "middle",
                                       "class": "dim" }, "hub"));
        hub_label = svg("text", { x: HUB.x + 44, y: HUB.y + 6 }, "");
        wire.appendChild(hub_label);
    }

    function add_dot(pkt) {
        var from = node_by_name(pkt.src);
        if (!from || dots.length > 80) return;
        var a = node_xy(from.id), to = node_by_name(pkt.dst);
        var small = pkt.proto === "csd";
        var path = [a, { x: HUB.x, y: HUB.y - 12 }];
        if (to && !pkt.lost) path.push(node_xy(to.id));
        var c = svg("circle", { r: small ? 2.5 : 5, fill: from.colour,
                                stroke: "var(--surface-1)", "stroke-width": small ? 0 : 2 });
        wire.appendChild(c);
        /* one caption at the hub, for the newest request */
        if (!small && !pkt.response) {
            hub_label.textContent = (pkt.lost ? "\u2715 lost: " : "") + pkt.kind + " from " + pkt.src;
            hub_label.setAttribute("fill", pkt.lost ? "var(--critical)" : "var(--text-primary)");
            hub_label_time = performance.now();
        }
        var label = null;
        dots.push({ c: c, label: label, path: path, start: performance.now(),
                    time: 350 * (path.length - 1) });
    }

    function animate() {
        var now = performance.now();
        for (var i = dots.length - 1; i >= 0; i--) {
            var d = dots[i], t = (now - d.start) / d.time;
            if (t >= 1) {
                d.c.remove();
                if (d.label) d.label.remove();
                dots.splice(i, 1);
                continue;
            }
            var segs = d.path.length - 1, s = Math.min(segs - 1, Math.floor(t * segs));
            var u = t * segs - s, p = d.path[s], q = d.path[s + 1];
            d.c.setAttribute("cx", p.x + (q.x - p.x) * u);
            d.c.setAttribute("cy", p.y + (q.y - p.y) * u);
            if (d.label) d.label.setAttribute("opacity", 1 - t * t);
        }
        hub_label.setAttribute("opacity", Math.max(0, 1 - (now - hub_label_time) / 1500));
        flush_terminals();
        requestAnimationFrame(animate);
    }

    /*
     * One packet, field by field, the way the thesis draws packet formats.
     */

    var FLOW_STRIPS = 60;       /* packets kept in the pane */
    var flow_queue = [];        /* arrived since the last repaint */
    var flow_held = false;

    function packet_strip(pkt, at) {
        var strip = el("div", { "class": "pstrip" });
        var title = el("div", { "class": "pkt-title" }), box = el("div", { "class": "pkt" });
        var from = node_by_name(pkt.src);
        var i, f, d, header = pkt.proto === "ikc" ? 3 : (pkt.kind === "CS_HELLO" ? 2 : 3);
        if (from) title.appendChild(el("span", { "class": "swatch", style: "--c:" + from.colour }));
        title.appendChild(el("span", { "class": "name" }, pkt.kind));
        title.appendChild(el("span", { "class": "meta" },
            pkt.src + " \u2192 " + pkt.dst + ", UDP port " + pkt.dport + ", " + pkt.bytes +
            " bytes, at " + at + " s" +
            (pkt.repeat ? ", repetition " + pkt.repeat : "") +
            (pkt.rtt !== undefined ? ", " + pkt.rtt.toFixed(0) + " ms after its request" : "") +
            (pkt.lost ? ", \u2715 lost on the wire" : "") +
            (pkt.fragmented ? ", continues in further Ethernet frames" : "")));
        for (i = 0; i < pkt.fields.length; i++) {
            f = pkt.fields[i];
            if (f.kind === "data" && f.bytes === 0) continue;
            d = el("div", { "class": "pf" + (i < header ? " hdr" : "") +
                                     (f.kind === "len" ? " len" : "") + (f.kind === "data" ? " data" : ""),
                            title: f.name + ": " + f.value });
            d.appendChild(el("div", { "class": "fn" }, f.name));
            d.appendChild(el("div", { "class": "fv" }, f.value === "" ? "\u00a0" : f.value));
            d.appendChild(el("div", { "class": "fb" }, f.bytes + (f.bytes === 1 ? " byte" : " bytes")));
            box.appendChild(d);
        }
        strip.appendChild(title);
        strip.appendChild(box);
        return strip;
    }

    /*
     * The flow is a pane of fixed height with one row per packet, oldest on
     * top, like the list below it. It is repainted a few times a second,
     * however many packets pass, and stays scrolled to the newest.
     */
    function paint_flow() {
        var flow = document.getElementById("pktflow"), i;
        if (flow_held || !flow_queue.length) {
            flow_queue = [];
            return;
        }
        if (flow.firstChild && flow.firstChild.className === "empty") flow.textContent = "";
        for (i = Math.max(0, flow_queue.length - FLOW_STRIPS); i < flow_queue.length; i++)
            flow.appendChild(packet_strip(flow_queue[i].pkt, flow_queue[i].at));
        flow_queue = [];
        while (flow.children.length > FLOW_STRIPS) flow.firstChild.remove();
        flow.scrollTop = flow.scrollHeight;
    }

    function hold_flow(held) {
        var b = document.getElementById("flow-pause");
        flow_held = held;
        b.textContent = held ? "resume" : "pause";
        b.setAttribute("aria-pressed", held);
        if (!held && selected_row) {
            selected_row.classList.remove("sel");
            selected_row = null;
        }
    }

    /* one packet picked from the list: hold the flow and show it at the end */
    function show_packet(pkt, at) {
        var flow = document.getElementById("pktflow"), strip = packet_strip(pkt, at);
        var old = flow.querySelector(".held");
        hold_flow(true);
        if (old) old.remove();
        if (flow.firstChild && flow.firstChild.className === "empty") flow.textContent = "";
        strip.classList.add("held");
        flow.appendChild(strip);
        flow.scrollTop = flow.scrollHeight;
    }

    /*
     * Packets
     */

    function on_hello(pkt) {
        var node = node_by_name(pkt.node);
        if (!node) return;
        node.last_hello = performance.now();
        if (node.ready && !node.down) node.state.textContent = "up";
        node.load = pkt.loadavg1;
        node.value.textContent = pkt.loadavg1.toFixed(2);
        node.fill.style.width = Math.min(100, pkt.loadavg1 / LOAD_SCALE * 100) + "%";
        if (!node.down) {
            node.mini_value.textContent = node.value.textContent;
            node.mini_fill.style.width = node.fill.style.width;
        }
        node.meter.setAttribute("aria-valuenow", pkt.loadavg1.toFixed(2));
        node.meter.title = "load averages: " + pkt.loadavg1.toFixed(2) + " (1 min), " +
            pkt.loadavg5.toFixed(2) + " (5 min), " + pkt.loadavg15.toFixed(2) + " (15 min)";
        node.runnable.textContent = pkt.active;
    }

    function count_tasks() {
        nodes.forEach(function (node) {
            var hosted = 0, shadows = 0, orphans = 0;
            for (var key in tasks) {
                if (tasks[key].origin === node.name) {
                    shadows++;
                    if (tasks[key].orphan) orphans++;
                } else if (tasks[key].remote === node.name && !tasks[key].orphan) {
                    hosted++;
                }
            }
            node.hosted.textContent = hosted;
            node.mini_jobs.textContent = "+" + hosted;
            node.shadows.textContent = shadows;
            node.orphans.textContent = orphans ? "\u26a0 " + orphans + (orphans === 1 ? " waits" : " wait") +
                " for a program that died with its node" : "";
        });
    }

    /*
     * A node has crashed: its own shadow tasks are gone, and those the
     * others keep for programs that ran on it wait for nothing. What it had
     * asked for and not been answered is forgotten, too.
     */
    function lose_tasks(node) {
        var key;
        for (key in tasks) {
            if (tasks[key].origin === node.name) delete tasks[key];
            else if (tasks[key].remote === node.name) tasks[key].orphan = true;
        }
        for (key in ended)
            if (key.indexOf(node.name + ":") === 0 || ended[key].indexOf(node.name + ":") === 0) delete ended[key];
        for (key in hub.waiting)
            if (hub.waiting[key].node === node.name) delete hub.waiting[key];
        count_tasks();
    }

    function who(name) {
        var td = el("td"), node = node_by_name(name);
        if (node) td.appendChild(el("span", { "class": "swatch", style: "--c:" + node.colour }));
        td.appendChild(document.createTextNode(name));
        return td;
    }

    function log_packet(pkt) {
        var at = seconds();
        if (pkt.response && !document.getElementById("show-acks").checked) return;
        var body = document.getElementById("log");
        var tr = el("tr", pkt.lost ? { "class": "lost" } : {});
        tr.appendChild(el("td", { "class": "num" }, at));
        tr.appendChild(who(pkt.src));
        tr.appendChild(who(pkt.dst));
        tr.appendChild(el("td", {}, pkt.kind + (pkt.repeat ? " ↻" + pkt.repeat : "")));
        tr.appendChild(el("td", { "class": "num" }, String(pkt.bytes)));
        tr.appendChild(el("td", { "class": "detail" },
                          (pkt.detail || "") + (pkt.lost ? " ✕ lost on the wire" : "")));
        tr.addEventListener("click", function () {
            show_packet(pkt, at);
            if (selected_row) selected_row.classList.remove("sel");
            selected_row = tr;
            tr.classList.add("sel");
        });
        body.insertBefore(tr, body.firstChild);
        while (body.children.length > MAX_LOG_ROWS) body.lastChild.remove();
        document.getElementById("log-empty").hidden = true;
        flow_queue.push({ pkt: pkt, at: at });
    }

    hub.on_packet(function (pkt) {
        var node;
        if (pkt.proto === "stats") {
            node = node_by_name(pkt.node);
            if (node) {
                node.stats = pkt;
                settle(node);
                show_queues(node);
            }
            return;
        }
        if (pkt.proto === "csd") {
            if (pkt.kind === "CS_HELLO") {
                on_hello(pkt);
                add_dot(pkt);
            }
            if (document.getElementById("show-csd").checked) log_packet(pkt);
            return;
        }
        add_dot(pkt);
        log_packet(pkt);
        node = node_by_name(pkt.src);
        if (node) node.talk++;
        if (pkt.lost) return;
        node = node_by_name(pkt.dst);
        if (pkt.kind === "PROC_GO_REQ" && pkt.go && node && !node.down) {
            /* it may be repeated although the program has run and ended */
            if (ended[pkt.src + ":" + pkt.o_pid] !== pkt.dst + ":" + pkt.r_pid)
                tasks[pkt.src + ":" + pkt.o_pid] = { origin: pkt.src, remote: pkt.dst, orphan: false };
        } else if (pkt.kind === "RESP" && pkt.status && pkt.request && pkt.request.kind === "PROC_GO_REQ") {
            /* refused: the node was restarted and does not know the program */
            delete tasks[pkt.dst + ":" + pkt.request.o_pid];
        } else if (pkt.kind === "EXIT_REQ") {
            delete tasks[pkt.dst + ":" + pkt.o_pid];
            ended[pkt.dst + ":" + pkt.o_pid] = pkt.src + ":" + pkt.r_pid;
        } else if (pkt.kind === "SIGNAL_REQ" && pkt.sig === 9) {
            delete tasks[pkt.src + ":" + pkt.o_pid];     /* a shadow task was killed */
        }
        count_tasks();
    });

    /*
     * Controls: they type into the console of the chosen node, so nothing
     * happens that could not be done by hand.
     */

    function target() {
        return nodes[document.getElementById("target").value - 1];
    }

    function type_on_target(text) {
        var node = target();
        if (node.down) return;
        node.emu.serial0_send(text);
        node.term.focus();
    }

    function enable_controls() {
        var controls = document.querySelectorAll(
            ".controls button[data-cmd], .controls button[data-key], .controls select");
        for (var i = 0; i < controls.length; i++) controls[i].disabled = false;
    }

    function setup_controls() {
        var buttons = document.querySelectorAll(".controls button[data-cmd], .controls button[data-key]");
        for (var i = 0; i < buttons.length; i++) {
            buttons[i].addEventListener("click", function () {
                if (this.hasAttribute("data-key")) type_on_target("\x03");
                else type_on_target(this.getAttribute("data-cmd") + "\n");
            });
        }
        /* placement is a setting of the csd of the node the programs are started on */
        document.getElementById("placement").addEventListener("change", function () {
            type_on_target((this.value ? "csm $(hostname) set .config.force_node " + this.value
                                       : "csm $(hostname) del .config.force_node") + "\n");
        });
        document.getElementById("flow-pause").addEventListener("click", function () {
            hold_flow(!flow_held);
        });
        document.getElementById("dock-size").addEventListener("click", function () {
            var tall = document.getElementById("dock").classList.toggle("tall"), flow = document.getElementById("pktflow");
            this.textContent = tall ? "smaller" : "larger";
            this.setAttribute("aria-pressed", tall);
            flow.scrollTop = flow.scrollHeight;
        });
        document.getElementById("loss").max = LOSS.length - 1;
        document.getElementById("loss").addEventListener("input", function () {
            set_loss(LOSS[this.value]);
        });
        document.querySelectorAll("[data-setting]").forEach(function (s) {
            s.addEventListener("change", function () {
                var now = Object.assign({}, wanted);
                now[s.dataset.setting] = +s.value;
                set_queues(now);
            });
        });
        document.getElementById("queue-defaults").addEventListener("click", function () {
            set_queues(QUEUES);
        });
        /* a browser that reloads a page may keep what was chosen before */
        set_queues(QUEUES);
        set_loss(0);
    }

    /* the loads in one row, as soon as the cards have gone behind the controls */
    function show_loads() {
        var cards = document.getElementById("cluster").getBoundingClientRect();
        var controls = document.querySelector(".controls").getBoundingClientRect();
        document.getElementById("loads").classList.toggle("show", cards.bottom < controls.bottom + 60);
    }

    /*
     * Packets per second on each cable: the Ethernet frames the node has
     * sent, averaged over the last two seconds.
     */
    var rate_history = [];

    function show_rates() {
        var now = performance.now(), i, total = 0, old, rate, rates = [];
        var sample = { t: now, sent: nodes.map(function (n) { return n.sent_total + (n.down ? 0 : n.port.sent); }),
                       talk: nodes.map(function (n) { return n.talk; }) };
        rate_history.push(sample);
        while (rate_history.length > 3) rate_history.shift();
        old = rate_history[0];
        if (sample === old) return;
        for (i = 0; i < nodes.length; i++) {
            rate = (sample.sent[i] - old.sent[i]) * 1000 / (now - old.t);
            total += rate;
            /*
             * The background shows what the kernels say to each other, and
             * how loaded they are. The
             * csd's ask each other for their data all the time, some 20
             * frames per second even when nothing runs: that is left out.
             */
            rates.push(nodes[i].down ? -1 : (sample.talk[i] - old.talk[i]) * 1000 / (now - old.t));
            rate_labels[i].textContent = nodes[i].down ? "cable dead" : rate.toFixed(rate < 10 ? 1 : 0) + " packets/s";
        }
        if (window.DkmRain) DkmRain.show(rates, nodes.map(function (n) { return n.load; }));
        rate_total.textContent = total.toFixed(total < 10 ? 1 : 0) + " packets/s in all";
    }

    function housekeeping() {
        var now = performance.now();
        for (var i = 0; i < nodes.length; i++) {
            if (!nodes[i].down && nodes[i].last_hello && now - nodes[i].last_hello > 8000)
                nodes[i].state.textContent = "silent";
            show_queues(nodes[i]);      /* keeps the waiting times moving */
        }
        show_settings();
        show_loads();                   /* the controls may have grown */
        document.getElementById("hub-stats").textContent =
            hub.frames + " frames so far" + (hub.dropped ? ", " + hub.dropped + " lost" : "");
    }

    /* what the guided use cases (dkm-scenarios.js) need */
    window.DkmDemo = {
        nodes: nodes,
        hub: hub,
        tasks: function () {
            return Object.keys(tasks).map(function (key) { return tasks[key]; });
        },
        power: function (i, on) {
            var node = nodes[i - 1];
            if (on === !!node.down) crash_or_restart(node);
        },
        send: function (i, text) {
            var node = nodes[i - 1];
            if (!node.down) node.emu.serial0_send(text);
        },
        loss: set_loss,
        /* without an argument: the defaults */
        queues: function (settings) {
            set_queues(Object.assign({}, QUEUES, settings));
        },
        placement: function (name) {
            document.getElementById("placement").value = name;
        },
    };

    draw_wire();
    for (var i = 1; i <= NODES; i++) nodes.push(make_node(i));
    setup_controls();
    setInterval(housekeeping, 500);
    window.addEventListener("scroll", show_loads, { passive: true });
    setInterval(paint_flow, 200);
    setInterval(show_rates, 1000);
    requestAnimationFrame(animate);
})();
