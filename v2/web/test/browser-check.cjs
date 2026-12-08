// SPDX-License-Identifier: GPL-2.0-or-later
// Open the demo page in headless Chromium and check that it works:
// the three nodes boot, the cards show load values from hello packets, and
// a program started with the page's button runs on another node.
//
//   python3 -m http.server 8080 -d web &
//   NODE_PATH=<dir with puppeteer-core> node web/test/browser-check.cjs \
//       [http://localhost:8080/] [screenshot.png]
"use strict";

const puppeteer = require("puppeteer-core");

const URL = process.argv[2] || "http://localhost:8080/";
const SHOT = process.argv[3] || "demo.png";
const CHROME = process.env.CHROME || "/usr/bin/chromium";

let failed = 0;
function check(name, ok, detail) {
    console.log((ok ? "ok   " : "FAIL ") + name + (ok || !detail ? "" : "\n     " + detail));
    if (!ok) failed++;
}

(async () => {
    const browser = await puppeteer.launch({
        executablePath: CHROME,
        headless: true,
        args: ["--no-sandbox", "--disable-gpu", "--disable-dev-shm-usage"],
    });
    const page = await browser.newPage();
    await page.setViewport({ width: 1900, height: 1500 });
    const errors = [];
    page.on("pageerror", e => errors.push(String(e)));
    page.on("console", m => { if (m.type() === "error") errors.push(m.text()); });

    const t0 = Date.now();
    await page.goto(URL, { waitUntil: "load" });

    const up = await page.waitForFunction(
        () => Array.from(document.querySelectorAll(".node-state")).filter(e => e.textContent === "up").length === 5,
        { timeout: 180000 }).then(() => true, () => false);
    check("five nodes boot in the page (" + ((Date.now() - t0) / 1000).toFixed(1) + " s)", up);

    const loads = await page.waitForFunction(
        () => Array.from(document.querySelectorAll(".figure .value")).every(e => /^\d+\.\d\d$/.test(e.textContent)),
        { timeout: 60000 }).then(() => true, () => false);
    check("every node card shows a load value from a hello packet", loads);

    // let the csd's exchange capabilities, then pin placement and start a program
    await new Promise(r => setTimeout(r, 12000));
    await page.select("#placement", "node2");
    await new Promise(r => setTimeout(r, 3000));
    await page.click('button[data-cmd="whereami"]');
    const exited = await page.waitForFunction(
        () => Array.from(document.querySelectorAll("#log tr")).some(tr => tr.children[3].textContent === "EXIT_REQ"),
        { timeout: 60000 }).then(() => true, () => false);
    const kinds = await page.evaluate(
        () => Array.from(document.querySelectorAll("#log tr")).map(tr => tr.children[3].textContent));
    check("the message log shows the life of a distributed process",
          exited && ["PROC_CREAT_REQ", "PROC_GO_REQ", "SYSCALL_REQ", "SYSCALL_RET_REQ", "EXIT_REQ"].every(k => kinds.includes(k)),
          JSON.stringify(kinds));

    // the serial port of the guest drains a moment after the process has exited
    const shown = await page.waitForFunction(
        () => /running on node2 as pid \d+, distributed from node1/.test(
            (document.querySelector(".term .xterm-rows") || { innerText: "" }).innerText.replace(/\s+/g, " ")),
        { timeout: 15000 }).then(() => true, () => false);
    const term = await page.evaluate(
        () => document.querySelector(".term .xterm-rows") ? document.querySelector(".term .xterm-rows").innerText : "");
    check("node1's terminal shows the output of the program that ran on node2", shown, term.slice(-400));

    await new Promise(r => setTimeout(r, 600));
    const fields = await page.evaluate(
        () => Array.from(document.querySelectorAll("#pktflow .pf .fn")).map(e => e.textContent));
    check("the packet flow shows the requests field by field",
          ["ver", "type", "req id", "o_pid"].every(f => fields.includes(f)), JSON.stringify(fields));
    const badges = await page.evaluate(
        () => Array.from(document.querySelectorAll("#queues .badge")).map(e => e.textContent));
    check("each node shows the state of its queues", badges.length === 5 && badges.every(b => !/no report/.test(b)),
          JSON.stringify(badges));

    // heavy I/O with packet loss: queues must fill and be reported as congested
    await page.click("#lossy");
    await page.click('button[data-cmd^="dd if=/dev/urandom"]');
    const jam = await page.waitForFunction(
        () => Array.from(document.querySelectorAll("#queues .badge")).some(e => /congested/.test(e.textContent)),
        { timeout: 60000 }).then(() => true, () => false);
    check("heavy I/O with packet loss shows up as congestion", jam);
    await page.screenshot({ path: SHOT.replace(/\.png$/, "-congested.png"), fullPage: true });
    await page.click("#lossy");
    await new Promise(r => setTimeout(r, 25000));
    // crash node5 and bring it back
    const crash = (await page.$$(".crash"))[4];
    await crash.click();
    const states = () => page.evaluate(() => Array.from(document.querySelectorAll(".node-state")).map(e => e.textContent));
    check("a crashed node is shown as crashed", (await states())[4] === "crashed", JSON.stringify(await states()));
    await new Promise(r => setTimeout(r, 19000));
    await page.select("#placement", "");
    await page.click('button[data-cmd="csm node1 tree .alive"]');
    const gone = await page.waitForFunction(
        () => { const t = document.querySelector(".term .xterm-rows").innerText;
                const i = t.lastIndexOf("tree .alive"); return i >= 0 && /node4/.test(t.slice(i)) && !/node5/.test(t.slice(i)); },
        { timeout: 20000 }).then(() => true, () => false);
    check("the other nodes drop it from their list of live nodes", gone);
    await crash.click();
    const back = await page.waitForFunction(
        () => Array.from(document.querySelectorAll(".node-state"))[4].textContent === "up",
        { timeout: 90000 }).then(() => true, () => false);
    check("restarted, it boots and is up again", back);

    const sticky = await page.evaluate(() => {
        window.scrollTo(0, 900);
        return document.querySelector(".controls").getBoundingClientRect().top;
    });
    check("the controls stay at the top when the page is scrolled", Math.abs(sticky) < 2, "top = " + sticky);
    await page.evaluate(() => window.scrollTo(0, 0));
    await page.click('button[data-cmd="mandel"]');
    await new Promise(r => setTimeout(r, 8000));
    await page.screenshot({ path: SHOT, fullPage: true });
    check("no script errors on the page", errors.length === 0, errors.slice(0, 5).join(" | "));

    console.log("\n" + (failed ? failed + " check(s) failed" : "all checks passed") + "; screenshot: " + SHOT);
    await browser.close();
    process.exit(failed ? 1 : 0);
})().catch(e => {
    console.log("FAIL browser check did not run: " + e);
    process.exit(1);
});
