// SPDX-License-Identifier: GPL-2.0-or-later
// Run the DKM cluster in v86 under Node.js: the same emulator, images and
// hub module the browser page uses, without a browser.
//
//   node v86-cluster.cjs [nodes]
//
// Boots the nodes, waits until the csd's have found each other, then starts
// programs on node1 and checks that they run on another node. Exit status 0
// if every check passes.
"use strict";

const path = require("path");
const { V86 } = require("../vendor/v86/libv86.js");
const { Hub } = require("../dkm-hub.js");

const WEB = path.join(__dirname, "..");
const N = parseInt(process.argv[2] || "3", 10);

const hub = new Hub();
const nodes = [];
const seen = { hello: {}, ikc: {}, stats: {} };
let failed = 0;

hub.on_packet(pkt => {
    if (pkt.proto === "csd" && pkt.kind === "CS_HELLO") seen.hello[pkt.node] = pkt;
    if (pkt.proto === "stats") seen.stats[pkt.node] = pkt;
    if (pkt.proto === "ikc") seen.ikc[pkt.kind] = (seen.ikc[pkt.kind] || 0) + 1;
});

for (let i = 1; i <= N; i++) {
    const emu = new V86({
        wasm_path: path.join(WEB, "vendor/v86/v86.wasm"),
        bios: { url: path.join(WEB, "vendor/bios/seabios.bin") },
        vga_bios: { url: path.join(WEB, "vendor/bios/vgabios.bin") },
        bzimage: { url: path.join(WEB, "images/bzImage") },
        initrd: { url: path.join(WEB, "images/initramfs.cpio.gz") },
        cmdline: "console=ttyS0 dkm.monitor dkm.node=" + i,
        // v86 loads the initrd at the 64 MB mark, so the guest needs more than that.
        memory_size: 96 * 1024 * 1024,
        autostart: true,
    });
    const node = { id: i, emu, out: "" };
    emu.add_listener("serial0-output-byte", b => { node.out += String.fromCharCode(b); });
    hub.attach(emu, "node" + i);
    nodes.push(node);
}

const sleep = ms => new Promise(r => setTimeout(r, ms));

async function until(cond, timeout, what) {
    const end = Date.now() + timeout;
    while (Date.now() < end) {
        if (cond()) return true;
        await sleep(100);
    }
    console.log("TIMEOUT waiting for " + what);
    return false;
}

// Run one shell command on a node; returns { status, out }.
async function sh(n, command, timeout = 60000) {
    const node = nodes[n - 1];
    node.out = "";
    node.emu.serial0_send('echo __DKM_""BEG__; ' + command + '; echo __DKM_""DONE_$?__\n');
    let m = null;
    await until(() => (m = /__DKM_DONE_(\d+)__/.exec(node.out)), timeout, command);
    const text = node.out.replace(/\r/g, "");
    const beg = text.indexOf("__DKM_BEG__\n");
    return {
        status: m ? parseInt(m[1], 10) : -1,
        out: text.slice(beg < 0 ? 0 : beg + 12, m ? text.indexOf(m[0]) : undefined),
    };
}

function check(name, ok, detail) {
    console.log((ok ? "ok   " : "FAIL ") + name + (ok || !detail ? "" : "\n     " + detail.trim()));
    if (!ok) failed++;
}

(async () => {
    const t0 = Date.now();
    let ok = await until(() => nodes.every(n => n.out.includes("ready")), 120000, "boot");
    check(N + " nodes boot to a shell in v86 (" + ((Date.now() - t0) / 1000).toFixed(1) + " s)", ok);
    if (!ok) {
        for (const n of nodes) console.log("--- node" + n.id + "\n" + n.out.slice(-1500));
        process.exit(1);
    }

    ok = await until(() => Object.keys(seen.hello).length === N, 30000, "hello packets");
    check("the hub decodes hello packets of all nodes", ok, JSON.stringify(Object.keys(seen.hello)));

    let r;
    for (let tries = 0; tries < 30; tries++) {
        r = await sh(1, "csm node1 get .app./bin/whereami.capnodes");
        if (nodes.every(n => r.out.includes("node" + n.id))) break;
        await sleep(1000);
    }
    check("csd on node1 knows all nodes can run the program",
          nodes.every(n => r.out.includes("node" + n.id)), r.out);

    r = await sh(1, "csm node1 set .config.force_node node2; whereami --exit 42");
    check("whereami started on node1 runs on node2",
          /running on node2 as pid \d+, distributed from node1/.test(r.out), r.out);
    check("its exit status comes back", r.status === 42, "status " + r.status);

    r = await sh(1, "echo only-on-node1 > /tmp/o.txt; dcat /tmp/o.txt; echo piped | dcat");
    check("files and pipes of the origin node are reachable",
          r.out.includes("only-on-node1") && r.out.includes("piped"), r.out);

    r = await sh(1, "whereami --sleep 30 & sleep 2; kill -TERM $!; wait $!; echo rc=$?");
    check("a signal to the shadow task ends the distributed process", r.out.includes("rc=143"), r.out);

    r = await sh(1, "csm node1 del .config.force_node; mandel -w 40 -h 6 -i 300 | tail -1");
    check("mandel runs to completion", /checksum \d+/.test(r.out), r.out);

    check("the hub saw the DKM conversation",
          seen.ikc.PROC_CREAT_REQ > 0 && seen.ikc.PROC_GO_REQ > 0 && seen.ikc.SYSCALL_REQ > 0 &&
          seen.ikc.SYSCALL_RET_REQ > 0 && seen.ikc.SIGNAL_REQ > 0 && seen.ikc.EXIT_REQ > 0,
          JSON.stringify(seen.ikc));

    r = await sh(1, "csm node1 set .config.force_node node2; dd if=/dev/urandom of=/tmp/io bs=1k count=64 2>/dev/null; " +
                    "for i in 1 2 3 4; do dcat /tmp/io | md5sum & done; wait; md5sum < /tmp/io");
    const sums = r.out.match(/[0-9a-f]{32}/g) || [];
    check("four parallel file copies through shadow tasks arrive unchanged",
          sums.length === 5 && sums.every(s => s === sums[0]), r.out);
    r = await sh(1, "matrix -t 2 -r 10 > /tmp/mx.out; echo rc=$?; grep -c 'on node2 (distributed from node1)' /tmp/mx.out");
    check("matrix draws from node2 through the shadow task on node1", /rc=0\s+1/.test(r.out), r.out);
    const st = seen.stats.node1;
    check("every ikcd reports its queues (node1: " + (st ? st.sent + " sent, " + st.received + " received" : "nothing") + ")",
          Object.keys(seen.stats).length === N && st && st.out.length === 3 && st.sent > 0,
          JSON.stringify(seen.stats));
    check("no request is left unanswered on the wire", Object.keys(hub.waiting).length === 0,
          JSON.stringify(hub.waiting));

    console.log("\n" + (failed ? failed + " check(s) failed" : "all checks passed") +
                ", " + hub.frames + " frames through the hub, " +
                ((Date.now() - t0) / 1000).toFixed(1) + " s");
    process.exit(failed ? 1 : 0);
})();
