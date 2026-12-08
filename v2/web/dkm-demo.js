// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * dkm-demo.js: the browser demo. Three v86 machines boot the DKM kernel,
 * dkm-hub.js connects their network cards, and this file shows what goes
 * over the wire.
 */
(function () {
    "use strict";

    var NODES = 3;
    var LOAD_SCALE = 2;         /* the meter is full at this one-minute load */
    var MAX_LOG_ROWS = 300;
    var SVG = "http://www.w3.org/2000/svg";

    if (location.protocol === "file:") {
        document.getElementById("file-notice").hidden = false;
        return;
    }

    var hub = new DkmHub.Hub();
    var t0 = performance.now();
    var nodes = [];
    var tasks = {};             /* "node2:57" -> origin node of a distributed process */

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

    /*
     * Node cards and terminals
     */

    function make_node(i) {
        var name = "node" + i;
        var colour = "var(--node-" + i + ")";
        var node = { id: i, name: name, colour: colour, ready: false, last_hello: 0, pending: [] };

        var card = el("div", { "class": "card", style: "--c:" + colour });
        var head = el("div", { "class": "node-name" });
        head.appendChild(el("span", { "class": "swatch" }));
        head.appendChild(el("span", {}, name + " · 10.0.0." + i));
        node.state = el("span", { "class": "node-state" }, "booting");
        head.appendChild(node.state);
        card.appendChild(head);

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
        card.appendChild(facts);
        document.getElementById("cluster").appendChild(card);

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
            theme: { background: "#111111", foreground: "#e6e6e6" },
        });
        node.term.open(tdiv);

        node.emu = new V86({
            wasm_path: "vendor/v86/v86.wasm",
            bios: { url: "vendor/bios/seabios.bin" },
            vga_bios: { url: "vendor/bios/vgabios.bin" },
            bzimage: { url: "images/bzImage" },
            initrd: { url: "images/initramfs.cpio.gz" },
            cmdline: "console=ttyS0 dkm.node=" + i,
            /* v86 loads the initrd at the 64 MB mark, so the guest needs more than that */
            memory_size: 96 * 1024 * 1024,
            autostart: true,
            disable_keyboard: true,
            disable_mouse: true,
            disable_speaker: true,
        });
        node.term.onData(function (data) {
            node.emu.serial0_send(data);
        });
        var tail = "";
        node.emu.add_listener("serial0-output-byte", function (byte) {
            node.pending.push(byte);
            if (!node.ready) {
                tail = (tail + String.fromCharCode(byte)).slice(-40);
                if (tail.indexOf("ready") >= 0) {
                    node.ready = true;
                    node.state.textContent = "up";
                    if (i === 1) enable_controls();
                }
            }
        });
        hub.attach(node.emu, name);
        return node;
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
     * The wire: nodes on top, the hub below, one cable each.
     */

    var wire = document.getElementById("wire");
    var HUB = { x: 450, y: 118 };
    var dots = [];

    function node_xy(i) {
        return { x: 150 + (i - 1) * 300, y: 46 };
    }

    function draw_wire() {
        for (var i = 1; i <= NODES; i++) {
            var p = node_xy(i);
            wire.appendChild(svg("path", { "class": "cable",
                d: "M" + p.x + " " + p.y + " L" + HUB.x + " " + (HUB.y - 12) }));
        }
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
        var label = null;
        if (!small && !pkt.response) {
            label = svg("text", { x: HUB.x + 44, y: HUB.y + 6,
                                  fill: pkt.lost ? "var(--critical)" : undefined },
                        (pkt.lost ? "✕ lost: " : "") + pkt.kind);
            wire.appendChild(label);
        }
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
        flush_terminals();
        requestAnimationFrame(animate);
    }

    /*
     * Packets
     */

    function on_hello(pkt) {
        var node = node_by_name(pkt.node);
        if (!node) return;
        node.last_hello = performance.now();
        if (node.ready) node.state.textContent = "up";
        node.value.textContent = pkt.loadavg1.toFixed(2);
        node.fill.style.width = Math.min(100, pkt.loadavg1 / LOAD_SCALE * 100) + "%";
        node.meter.setAttribute("aria-valuenow", pkt.loadavg1.toFixed(2));
        node.meter.title = "load averages: " + pkt.loadavg1.toFixed(2) + " (1 min), " +
            pkt.loadavg5.toFixed(2) + " (5 min), " + pkt.loadavg15.toFixed(2) + " (15 min)";
        node.runnable.textContent = pkt.active;
    }

    function count_tasks() {
        var hosted = {}, shadows = {};
        for (var key in tasks) {
            var remote = key.split(":")[0];
            hosted[remote] = (hosted[remote] || 0) + 1;
            shadows[tasks[key]] = (shadows[tasks[key]] || 0) + 1;
        }
        for (var i = 0; i < nodes.length; i++) {
            nodes[i].hosted.textContent = hosted[nodes[i].name] || 0;
            nodes[i].shadows.textContent = shadows[nodes[i].name] || 0;
        }
    }

    function who(name) {
        var td = el("td"), node = node_by_name(name);
        if (node) td.appendChild(el("span", { "class": "swatch", style: "--c:" + node.colour }));
        td.appendChild(document.createTextNode(name));
        return td;
    }

    function log_packet(pkt) {
        if (pkt.response && !document.getElementById("show-acks").checked) return;
        var body = document.getElementById("log");
        var tr = el("tr", pkt.lost ? { "class": "lost" } : {});
        tr.appendChild(el("td", { "class": "num" }, ((performance.now() - t0) / 1000).toFixed(1)));
        tr.appendChild(who(pkt.src));
        tr.appendChild(who(pkt.dst));
        tr.appendChild(el("td", {}, pkt.kind));
        tr.appendChild(el("td", { "class": "detail" },
                          (pkt.detail || "") + (pkt.lost ? " ✕ lost on the wire" : "")));
        body.insertBefore(tr, body.firstChild);
        while (body.children.length > MAX_LOG_ROWS) body.lastChild.remove();
        document.getElementById("log-empty").hidden = true;
    }

    hub.on_packet(function (pkt) {
        if (pkt.proto === "csd") {
            if (pkt.kind === "HELLO") {
                on_hello(pkt);
                add_dot(pkt);
            }
            return;
        }
        add_dot(pkt);
        log_packet(pkt);
        if (pkt.lost) return;
        if (pkt.kind === "PROC_GO" && pkt.go) {
            tasks[pkt.dst + ":" + pkt.r_pid] = pkt.src;
        } else if (pkt.kind === "EXIT") {
            delete tasks[pkt.src + ":" + pkt.r_pid];
        }
        count_tasks();
    });

    /*
     * Controls: they type into node1's console, so nothing happens that
     * could not be done by hand.
     */

    function type_on_node1(command) {
        nodes[0].emu.serial0_send(command + "\n");
        nodes[0].term.focus();
    }

    function enable_controls() {
        var controls = document.querySelectorAll(".controls button, .controls select, .controls input");
        for (var i = 0; i < controls.length; i++) controls[i].disabled = false;
    }

    function setup_controls() {
        var buttons = document.querySelectorAll(".controls button");
        for (var i = 0; i < buttons.length; i++) {
            buttons[i].addEventListener("click", function () {
                type_on_node1(this.getAttribute("data-cmd"));
            });
        }
        document.getElementById("placement").addEventListener("change", function () {
            type_on_node1(this.value ? "csm node1 set .config.force_node " + this.value
                                     : "csm node1 del .config.force_node");
        });
        document.getElementById("lossy").addEventListener("change", function () {
            hub.drop_percent = this.checked ? 20 : 0;
        });
    }

    function housekeeping() {
        var now = performance.now();
        for (var i = 0; i < nodes.length; i++) {
            if (nodes[i].last_hello && now - nodes[i].last_hello > 8000)
                nodes[i].state.textContent = "silent";
        }
        document.getElementById("hub-stats").textContent =
            hub.frames + " frames so far" + (hub.dropped ? ", " + hub.dropped + " lost." : ".");
    }

    draw_wire();
    for (var i = 1; i <= NODES; i++) nodes.push(make_node(i));
    setup_controls();
    setInterval(housekeeping, 1000);
    requestAnimationFrame(animate);
})();
