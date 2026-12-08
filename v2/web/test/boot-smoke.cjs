// SPDX-License-Identifier: GPL-2.0-or-later
// Smoke test: boot N nodes in v86 under Node.js, bridge their NICs, run one
// command on node1 and print the serial output.
"use strict";
const path = require("path");
const { V86 } = require("../vendor/v86/libv86.js");

const WEB = path.join(__dirname, "..");
const N = parseInt(process.argv[2] || "2", 10);
const CMD = process.argv[3] || "hostname; ping -c 2 10.0.0.2 | tail -2; cat /proc/loadavg";

const nodes = [];
for (let i = 1; i <= N; i++) {
    const emu = new V86({
        wasm_path: path.join(WEB, "vendor/v86/v86.wasm"),
        bios: { url: path.join(WEB, "vendor/bios/seabios.bin") },
        vga_bios: { url: path.join(WEB, "vendor/bios/vgabios.bin") },
        bzimage: { url: path.join(WEB, "images/bzImage") },
        initrd: { url: path.join(WEB, "images/initramfs.cpio.gz") },
        cmdline: "console=ttyS0 dkm.node=" + i,
        // v86 loads the initrd at the 64 MB mark, so the guest needs more than that.
        memory_size: 96 * 1024 * 1024,
        autostart: true,
    });
    const node = { id: i, emu, out: "" };
    emu.add_listener("serial0-output-byte", b => { node.out += String.fromCharCode(b); });
    nodes.push(node);
}
for (const a of nodes) {
    a.emu.add_listener("net0-send", data => {
        for (const b of nodes) if (b !== a) b.emu.bus.send("net0-receive", data);
    });
}

const t0 = Date.now();
let sent = false;
const timer = setInterval(() => {
    const ready = nodes.every(n => n.out.includes("ready"));
    if (ready && !sent) {
        sent = true;
        console.log("all nodes ready after", ((Date.now() - t0) / 1000).toFixed(1), "s");
        nodes[0].out = "";
        nodes[0].emu.serial0_send('echo __DKM_""BEG__; ' + CMD + '; echo __DKM_""DONE_$?__\n');
    }
    if (sent && /__DKM_DONE_\d+__/.test(nodes[0].out)) {
        console.log(nodes[0].out.replace(/\r/g, ""));
        clearInterval(timer);
        process.exit(0);
    }
    if (Date.now() - t0 > 180000) {
        console.log("TIMEOUT");
        for (const n of nodes) console.log("--- node" + n.id + "\n" + n.out.slice(-2500));
        process.exit(1);
    }
}, 250);
