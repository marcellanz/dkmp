// SPDX-License-Identifier: GPL-2.0-or-later
// Run the guided use cases and read the theses in headless Chromium.
//
//   python3 -m http.server 8080 -d web &
//   NODE_PATH=<dir with puppeteer-core> node web/test/scenarios-check.cjs \
//       [http://localhost:8080/] [directory for screenshots] [part ...]
//
// Parts: remote network crash stuck restart theses. They do not depend on each other
// and run at the same time, each in a browser of its own; all by default.
"use strict";

const puppeteer = require("puppeteer-core");

const URL = process.argv[2] || "http://localhost:8080/";
const SHOTS = process.argv[3] || ".";
const CHROME = process.env.CHROME || "/usr/bin/chromium";
const sleep = ms => new Promise(r => setTimeout(r, ms));

class Part {
    constructor(name) { this.name = name; this.lines = []; this.failed = 0; this.errors = []; }

    check(what, ok, detail) {
        this.lines.push((ok ? "ok   " : "FAIL ") + what + (ok || !detail ? "" : "\n     " + detail));
        if (!ok) this.failed++;
    }

    async open(hash = "") {
        this.browser = await puppeteer.launch({
            executablePath: CHROME, headless: true,
            args: ["--no-sandbox", "--disable-gpu", "--disable-dev-shm-usage"],
        });
        const page = this.page = await this.browser.newPage();
        await page.setViewport({ width: 1600, height: 1100 });
        page.on("pageerror", e => this.errors.push(String(e)));
        page.on("console", m => { if (m.type() === "error") this.errors.push(m.text()); });
        page.on("response", r => { if (r.status() >= 400) this.errors.push(r.status() + " " + r.url()); });
        await page.goto(URL + hash, { waitUntil: "load" });
    }

    wait(fn, timeout, arg) {
        return this.page.waitForFunction(fn, { timeout, polling: 200 }, arg).then(() => true, () => false);
    }
    text(n) { return this.page.evaluate(i => DkmDemo.nodes[i].text, n - 1); }
    status() { return this.page.$eval("#status", e => e.dataset.state + ": " + e.innerText); }
    levels() { return this.page.evaluate(() => DkmRain.level.map(v => +v.toFixed(2))); }
    shot(name) { return this.page.screenshot({ path: SHOTS + "/" + name + ".png" }); }

    async run(name) {
        await this.wait(() => !document.querySelector(".scenario button").disabled, 120000);
        this.t0 = Date.now();
        await this.page.click('.scenario[data-scenario="' + name + '"] button');
    }
    // the step with this title has begun
    step(title) {
        return this.wait(t => document.getElementById("status").innerText.includes(t) ||
                              document.getElementById("status").dataset.state === "failed", 240000, title);
    }
    async done() {
        await this.wait(() => /done|failed/.test(document.getElementById("status").dataset.state), 280000);
        const s = await this.status();
        this.check("the use case completes (" + Math.round((Date.now() - this.t0) / 1000) + " s)", s.startsWith("done"), s);
    }
    async reset() {
        await this.page.click("#stop-scenario");
        this.check("stop and reset", await this.wait(() => document.getElementById("status").hidden, 90000), await this.status());
        await sleep(3000);
        const n = () => this.page.evaluate(() => [DkmDemo.tasks().length, document.querySelectorAll("#log tr").length,
            document.querySelector("#log td") && document.querySelector("#log td").textContent].join());
        const a = await n();
        await sleep(5000);
        const b = await n();
        this.check("after it nothing is distributed any more", a === b && a.startsWith("0,"), a + " / " + b);
    }
}

const PARTS = {
    async remote(p) {
        await p.open();
        await p.run("remote");
        await p.done();
        p.check("matrix runs on node2 for node1", /on node2 \(distributed from node1\)/.test(
            await p.page.$eval(".term .xterm-rows", e => e.innerText)));
        await sleep(4000);
        const l = await p.levels();
        p.check("the rain is denser for the two nodes that talk", Math.min(l[0], l[1]) > Math.max(l[2], l[3], l[4]) + 0.3,
                JSON.stringify(l));
        const seen = await p.page.evaluate(() => ["wire", "terminals"].map(id => {
            const r = document.getElementById(id).getBoundingClientRect();
            return r.top > 0 && r.top + 150 < innerHeight;
        }));
        p.check("wire and consoles are on the screen", seen.every(Boolean), JSON.stringify(seen));
        await p.shot("remote");
        await p.reset();
    },

    async network(p) {
        await p.open();
        await p.run("network");
        await p.step("every fifth packet is lost");
        p.check("a queue is reported as congested", await p.wait(() =>
            [...document.querySelectorAll("#queues .badge")].some(e => /congested/.test(e.textContent)), 60000));
        await p.shot("network");
        await p.done();
        const sums = (await p.text(1)).match(/[0-9a-f]{32}/g) || [];
        p.check("seven equal checksums", sums.length === 7 && new Set(sums).size === 1, sums.join());
        p.check("packets were lost", await p.page.evaluate(() => DkmDemo.hub.dropped > 0));
        await p.reset();
    },

    async crash(p) {
        await p.open();
        await p.run("crash");
        p.check("all five nodes are loaded", await p.wait(() => DkmDemo.nodes.every(n => n.load >= 0.5), 150000));
        await p.shot("crash-load");
        await p.step("The others notice");
        const l = await p.levels();
        p.check("the rain of the crashed nodes is dark", l[3] < 0 && l[4] < 0, JSON.stringify(l));
        p.check("a card says that shadow tasks wait for nothing",
                await p.page.evaluate(() => [...document.querySelectorAll(".orphans")].some(e => /died with its node/.test(e.textContent))));
        await p.shot("crash-dead");
        await p.step("orphaned shadow tasks");
        p.check("the restarted nodes run programs again",
                await p.page.evaluate(() => DkmDemo.nodes.every(n => n.ready && !n.down)));
        await p.shot("crash-back");
        await p.done();
        const left = await p.page.evaluate(async () => {
            const out = [];
            for (const n of [1, 2, 3]) {
                DkmDemo.nodes[n - 1].text = "";
                DkmDemo.send(n, "echo left=$(grep -c ^shadow: /proc/dkm)=\n");
            }
            await new Promise(r => setTimeout(r, 4000));
            for (const n of [1, 2, 3]) out.push((/left=(\d+)=/.exec(DkmDemo.nodes[n - 1].text) || [])[1]);
            return out.join();
        });
        p.check("the kernels have no shadow task left either", left === "0,0,0", left);
        await p.reset();
    },

    // a console stuck on a program whose node died; crash pressed by hand
    async stuck(p) {
        await p.open();
        await p.run("remote");
        await p.done();
        await p.page.evaluate(() => document.querySelectorAll(".crash")[1].click());
        await sleep(2000);
        p.check("node1's card shows the orphan",
                await p.page.evaluate(() => /1 waits/.test(document.querySelector(".orphans").textContent)));
        await p.reset();
        await p.run("remote");
        await sleep(1500);
        await p.page.click('.scenario[data-scenario="network"] button');     // change one's mind
        await p.step("Six programs copy a file on a good network");
        p.check("another use case can be started at any time", /good network/.test(await p.status()), await p.status());
    },

    // A restarted node numbers its requests from its clock. If that looked old to
    // the others they used to drop everything it sent. Here the clock is moved so
    // that it does: 73 to 146 seconds after the last boot.
    async restart(p) {
        await p.open();
        await p.wait(() => DkmDemo.nodes.every(n => n.ready), 60000);
        await sleep(12000);
        // six programs in a row, so that each of the three sending threads is used
        const six = async () => {
            await p.page.evaluate(() => {
                DkmDemo.nodes[0].text = "";
                DkmDemo.send(1, "csm node1 set .config.force_node node4; for i in 1 2 3 4 5 6; do whereami; done\n");
            });
            const n = () => (DkmDemo.nodes[0].text.match(/running on node4 as pid/g) || []).length;
            await p.wait(() => (DkmDemo.nodes[0].text.match(/running on node4 as pid/g) || []).length >= 6, 15000);
            return p.page.evaluate(n);
        };
        let n = await six();
        p.check("node4 runs six programs for node1", n === 6, n + " of 6");
        await p.page.evaluate(() => {
            DkmDemo.power(4, false);
            const Real = Date;
            window.Date = class extends Real {
                constructor(...a) { if (a.length) super(...a); else super(Real.now() + 85000); }
                static now() { return Real.now() + 85000; }
            };
            DkmDemo.power(4, true);
        });
        await p.wait(() => DkmDemo.nodes[3].ready, 60000);
        await sleep(12000);
        n = await six();
        p.check("and six more after it was restarted", n === 6, n + " of 6");
    },

    async theses(p) {
        await p.open("#thesis-1999/p13");
        for (const [year, pages, word] of [["1999", 60, "Verteilung"], ["2026", 37, "shadow task"]]) {
            const box = "#thesis-" + year;
            await p.page.click('.tabs a[data-tab="thesis-' + year + '"]');
            const ok = await p.wait(b => {
                const i = document.querySelector(b + " .sheet img");
                return i && i.complete && i.naturalWidth > 0;
            }, 30000, box);
            const n = await p.page.$$eval(box + " .sheet", s => s.length);
            p.check(year + ": all " + pages + " pages", ok && n === pages, n + " sheets");
            const links = await p.page.$$eval(box + " .toc a", a => a.map(e => e.getAttribute("href").slice(1).replace("/", "-")));
            p.check(year + ": every entry of the contents has its page",
                    links.length > 15 && await p.page.evaluate(l => l.every(id => document.getElementById(id)), links));
            await p.page.evaluate(b => document.querySelectorAll(b + " .toc a.d0")[5].click(), box);
            await sleep(1500);
            p.check(year + ": the contents jump", await p.page.evaluate(() => scrollY > 1000));
            p.check(year + ": the text can be searched", await p.page.$eval(box + " .sheets", (e, w) => e.textContent.includes(w), word));
            await p.shot("thesis-" + year);
        }
        const at = await p.page.evaluate(() => scrollY);
        await p.page.click('.tabs a[data-tab="thesis-1999"]');
        await sleep(600);
        await p.page.click('.tabs a[data-tab="thesis-2026"]');
        await sleep(600);
        const again = await p.page.evaluate(() => scrollY);
        p.check("a tab opens where it was left", at > 1000 && Math.abs(at - again) < 5, at + " / " + again);
        await p.page.click('.tabs a[data-tab="simulator"]');
        p.check("back to the simulator, which has kept running", await p.wait(() =>
            !document.getElementById("simulator").hidden && DkmDemo.nodes.every(n => n.ready), 60000));
        await p.page.evaluate(() => { document.querySelector("details.manual").open = true; scrollTo(0, 0); });
        await sleep(500);
        await p.shot("top");
        await p.page.setViewport({ width: 420, height: 900 });
        await sleep(800);
        p.check("on a phone nothing sticks out sideways",
                await p.page.evaluate(() => document.documentElement.scrollWidth <= innerWidth + 1),
                await p.page.evaluate(() => document.documentElement.scrollWidth + " px"));
        await p.shot("phone");
    },
};

(async () => {
    const names = process.argv.length > 4 ? process.argv.slice(4) : Object.keys(PARTS);
    const parts = await Promise.all(names.map(async name => {
        const p = new Part(name);
        try {
            await PARTS[name](p);
        } catch (e) {
            p.check("the check ran to its end", false, String(e));
        }
        p.check("no script errors or missing files", !p.errors.length, p.errors.slice(0, 5).join(" | "));
        if (p.browser) await p.browser.close();
        console.log("== " + name + "\n" + p.lines.join("\n"));
        return p;
    }));
    const failed = parts.reduce((n, p) => n + p.failed, 0);
    console.log("\n" + (failed ? failed + " check(s) failed" : "all checks passed"));
    process.exit(failed ? 1 : 0);
})();
