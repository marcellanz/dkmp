// SPDX-License-Identifier: GPL-2.0-or-later
// Run the guided use cases and read the theses in headless Chromium.
//
//   python3 -m http.server 8080 -d web &
//   NODE_PATH=<dir with puppeteer-core> node web/test/scenarios-check.cjs \
//       [http://localhost:8080/] [directory for screenshots] [part ...]
//
// Parts: remote ring network crash queues stuck restart load theses. They do not depend on each other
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
    // what is seen of the rain in each band, over two seconds: how much green
    // there is (0 to 255), and how much of it changes between two looks
    rain() {
        return this.page.evaluate(async () => {
            const c = document.getElementById("rain"), look = () => {
                const d = c.getContext("2d").getImageData(0, 0, c.width, c.height).data;
                const s = [];
                for (let y = 0; y < c.height; y += 3)
                    for (let x = 0; x < c.width; x++) s.push(d[(y * c.width + x) * 4 + 1]);
                return s;
            };
            const green = [0, 0, 0, 0, 0], moved = [0, 0, 0, 0, 0], ground = 17, LOOKS = 5;
            let old = look();
            for (let k = 0; k < LOOKS; k++) {
                await new Promise(r => setTimeout(r, 400));
                const now = look(), per = now.length / 5 * LOOKS;
                now.forEach((v, i) => {
                    const band = Math.min(4, Math.floor((i % c.width) * 5 / c.width));
                    green[band] += Math.max(0, v - ground - 6) / per;
                    if (Math.abs(v - old[i]) > 12) moved[band] += 100 / per;
                });
                old = now;
            }
            return { green: green.map(v => +v.toFixed(1)), moved: moved.map(v => +v.toFixed(1)) };
        });
    }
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
        await p.wait(() => !document.querySelector(".scenario button").disabled, 120000);
        await sleep(3000);
        const quiet = await p.rain();
        p.check("the rain falls in every band although nothing runs", Math.min(...quiet.moved) > 1, JSON.stringify(quiet));
        await p.shot("quiet");
        await p.run("remote");
        await p.done();
        p.check("matrix runs on node2 for node1", /on node2 \(distributed from node1\)/.test(
            await p.page.$eval(".term .xterm-rows", e => e.innerText)));
        await sleep(4000);
        const l = await p.levels();
        p.check("the rain is denser for the two nodes that talk", Math.min(l[0], l[1]) > Math.max(l[2], l[3], l[4]) + 0.3,
                JSON.stringify(l));
        const busy = await p.rain();
        p.check("and it can be seen: half as much green again as the others",
                Math.min(busy.green[0], busy.green[1]) > 1.5 * Math.max(...busy.green.slice(2)), JSON.stringify(busy));
        p.lines.push("     quiet " + JSON.stringify(quiet) + "\n     busy  " + JSON.stringify(busy));
        const seen = await p.page.evaluate(() => ["wire", "pktflow", "terminals"].map(id => {
            const r = document.getElementById(id).getBoundingClientRect();
            return r.top > 0 && r.top + 150 < innerHeight;
        }));
        p.check("wire, packets and consoles are on the screen", seen.every(Boolean), JSON.stringify(seen));
        // wherever the page is scrolled to: the network at the bottom, the loads on top
        const look = [];
        for (const at of [0, 0.35, 0.7, 1]) {
            await p.page.evaluate(at => scrollTo(0, at * document.documentElement.scrollHeight), at);
            await sleep(300);
            look.push(await p.page.evaluate(() => {
                const on = id => {
                    const r = document.getElementById(id).getBoundingClientRect();
                    return r.height > 0 && r.top >= 0 && r.bottom <= innerHeight + 1;
                };
                const row = document.getElementById("loads");
                return { net: on("wire") && on("pktflow"), loads: on("cluster") || on("loads") || !row.classList.contains("show"),
                         row: row.classList.contains("show") && [...row.querySelectorAll("b")].every(b => /^\d+\.\d\d$/.test(b.textContent)) };
            }));
        }
        p.check("wire and packets stay on the screen when the page is scrolled", look.every(l => l.net), JSON.stringify(look));
        p.check("the node cards become a row of loads", !look[0].row && look.slice(1).every(l => l.row && l.loads), JSON.stringify(look));
        await p.page.evaluate(() => scrollTo(0, 0));
        await p.shot("remote");
        await p.reset();
    },

    async ring(p) {
        await p.open();
        await p.run("ring");
        await p.done();
        const at = () => p.page.evaluate(() => [...document.querySelectorAll(".term .xterm-rows")].map(e =>
            (/matrix: pid \d+ on (node\d) \(distributed from (node\d)\)/.exec(e.innerText) || []).slice(1).join("<")).join());
        // a console that is not on the screen is not repainted: look at each
        const lines = [];
        for (let i = 0; i < 5; i++) {
            await p.page.evaluate(i => document.querySelectorAll(".term")[i].scrollIntoView({ block: "center" }), i);
            await sleep(600);
            lines.push((await at()).split(",")[i]);
        }
        p.check("every console is drawn by the next node", lines.join() ===
            "node2<node1,node3<node2,node4<node3,node5<node4,node1<node5", lines.join());
        await sleep(4000);
        const l = await p.levels();
        p.check("the rain is dense everywhere", Math.min(...l) > 0.5, JSON.stringify(l));
        await p.shot("ring");
        await p.reset();
    },

    // the settings of the queues and the slider for the packet loss
    async queues(p) {
        await p.open();
        await p.wait(() => DkmDemo.nodes.every(n => n.ready && n.stats), 120000);
        const steps = [];
        for (let i = 0; i < 12; i++) steps.push(await p.page.$eval("#loss", (e, v) => {
            e.value = v;
            e.dispatchEvent(new Event("input", { bubbles: true }));
            return DkmDemo.hub.drop_percent + "=" + document.getElementById("loss-value").textContent;
        }, i));
        p.check("the slider goes from 0 to 30 %, finer at the lower end", steps.join() ===
            [0, 0.5, 1, 2, 3, 5, 7.5, 10, 15, 20, 25, 30].map(v => v + "=" + v + " %").join(), steps.join());
        await p.page.evaluate(() => DkmDemo.loss(0));

        const set = (k, v) => p.page.select('[data-setting="' + k + '"]', String(v));
        const used = c => p.wait(c => DkmDemo.nodes.every(n => n.stats && JSON.stringify(
            [n.stats.config.out, n.stats.config["in"], n.stats.config.repeat, n.stats.config.room, n.stats.out.length]) === c), 20000,
            JSON.stringify(c));
        const rows = () => p.page.evaluate(() => document.querySelectorAll("#queues .qrow").length);
        await set("out", 8); await set("in", 1); await set("repeat", 250); await set("room", 2);
        p.check("every ikcd takes the settings", await used([8, 1, 250, 2, 8]));
        await sleep(700);
        p.check("eight outgoing queues are drawn", await rows() === 5 * 10, String(await rows()));
        await p.page.evaluate(() => document.getElementById("queues-card").scrollIntoView());
        await sleep(300);
        await p.shot("queues");

        // change them under load and loss: nothing may be lost, doubled or overtaken
        await sleep(8000);
        await p.page.evaluate(() => {
            DkmDemo.nodes[0].text = "";
            DkmDemo.loss(5);
            DkmDemo.send(1, "csm node1 set .config.force_node node2; dd if=/dev/urandom of=/tmp/io bs=1k count=128 2>/dev/null; " +
                "for i in 1 2 3 4 5 6; do dcat /tmp/io | md5sum & done; wait; md5sum < /tmp/io; echo copied-$((40+2))\n");
        });
        let done = false, changes = 0;
        for (; !done && changes < 40; changes++) {
            await set("out", [1, 8, 2, 6][changes % 4]);
            await set("room", [1, 0, 4][changes % 3]);
            done = await p.wait(() => /copied-42/.test(DkmDemo.nodes[0].text), 1500);
        }
        const sums = (await p.text(1)).match(/[0-9a-f]{32}/g) || [];
        p.check("seven equal checksums although the queues were changed " + changes + " times on the way",
                changes > 2 && sums.length === 7 && new Set(sums).size === 1, sums.join());
        await p.page.evaluate(() => DkmDemo.loss(0));

        await set("out", 1); await set("room", 4);
        await used([1, 1, 250, 4, 1]);
        await p.page.evaluate(() => { DkmDemo.power(5, false); DkmDemo.power(5, true); });
        await p.wait(() => DkmDemo.nodes[4].ready, 60000);
        p.check("a restarted node gets them again", await used([1, 1, 250, 4, 1]));
        await p.page.click("#queue-defaults");
        p.check("the defaults come back", await used([3, 3, 1000, 0, 3]));
        await sleep(700);
        p.check("the page says so", /in use on every node/.test(await p.page.$eval("#queue-state", e => e.textContent)));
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
        p.check("all five nodes are loaded", await p.wait(() => DkmDemo.nodes.every(n => n.load >= 0.3), 180000));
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
        const again = await p.rain();
        p.check("and it rains in their bands again", Math.min(...again.moved) > 1, JSON.stringify(again));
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

    // a node that only computes, and says nothing to the others
    async load(p) {
        await p.open();
        await p.wait(() => DkmDemo.nodes.every(n => n.ready), 60000);
        await sleep(5000);
        await p.page.evaluate(() => DkmDemo.send(3, "burn 40 & burn 40 &\n"));
        p.check("node3 is loaded", await p.wait(() => DkmDemo.nodes[2].load >= 0.4, 60000));
        await sleep(4000);
        const l = await p.levels(), r = await p.rain();
        const others = a => Math.max(...a.filter((v, i) => i !== 2));
        p.check("the rain is denser for the node that computes", l[2] > others(l) + 0.3, JSON.stringify(l));
        p.check("and it can be seen", r.green[2] > 1.5 * others(r.green), JSON.stringify(r));
        p.lines.push("     levels " + JSON.stringify(l) + " " + JSON.stringify(r));
        await p.shot("load");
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
            const rain = await p.rain();
            p.check(year + ": the rain falls behind it", Math.min(...rain.moved) > 1, JSON.stringify(rain));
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
