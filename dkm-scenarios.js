// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * dkm-scenarios.js: four guided use cases.
 *
 * A use case is a list of steps. A step does what one could do by hand
 * (type into a console, press crash) and then waits until its effect has
 * been seen: on the wire, in a console or in a node. If that does not
 * happen in time the use case stops and says what was missing; no step is
 * ticked off on the strength of a timer alone. Starting a use case, or
 * "stop and reset", first brings the cluster back to where it began.
 */
(function () {
    "use strict";

    var demo = window.DkmDemo;
    if (!demo) return;              /* opened from a file: nothing runs */

    var ALL = [1, 2, 3, 4, 5];
    var DISCOVERY = 12000;          /* ms after boot until the csd's know each other */
    var LOADED = 0.3;               /* a node with this one-minute load is seen to work */
    var CANCELLED = new Error("cancelled");

    var status = document.getElementById("status");
    var say_title = status.querySelector("b"), say_text = status.querySelector(".step span");
    var cards = Array.prototype.slice.call(document.querySelectorAll(".scenario"));
    var run = 0;                    /* counts up: what belongs to an older run gives up */
    var seen = [];                  /* requests on the wire since the step began */
    var up_since = 0;               /* when the last node came up */
    var follow = true;              /* scroll along, until the reader scrolls */

    demo.hub.on_packet(function (pkt) {
        if (pkt.proto !== "ikc" || pkt.lost) return;
        seen.push(pkt);
        if (seen.length > 6000) seen.shift();
    });

    /*
     * Waiting
     */

    function sleep(ms) {
        var mine = run;
        return new Promise(function (resolve, reject) {
            setTimeout(function () {
                if (mine === run) resolve();
                else reject(CANCELLED);
            }, ms);
        });
    }

    async function until(cond, timeout) {
        var end = performance.now() + timeout;
        while (!cond()) {
            if (performance.now() > end) return false;
            await sleep(200);
        }
        return true;
    }

    async function expect(cond, seconds, what) {
        if (!await until(cond, seconds * 1000))
            throw new Error(what + " within " + seconds + " seconds");
    }

    /*
     * The nodes
     */

    function node(n) {
        return demo.nodes[n - 1];
    }

    function type(n, command) {
        demo.send(n, command + "\n");
    }

    /* type a command and wait for output; the pattern must not match its echo */
    async function ask(n, command, pattern, seconds) {
        node(n).text = "";
        type(n, command);
        return until(function () { return pattern.test(node(n).text); }, seconds * 1000);
    }

    function pin(n, to) {
        if (document.getElementById("target").value === String(n)) demo.placement(to || "");
        type(n, to ? "csm node" + n + " set .config.force_node " + to
                   : "csm node" + n + " del .config.force_node");
    }

    function requests(kind, from, to) {
        return seen.filter(function (p) {
            return p.kind === kind && (!from || p.src === from) && (!to || p.dst === to);
        }).length;
    }

    function hosted(name) {
        return demo.tasks().filter(function (t) { return t.remote === name && !t.orphan; }).length;
    }

    function orphans(name) {
        return demo.tasks().filter(function (t) { return t.orphan && (!name || t.origin === name); }).length;
    }

    function all_up() {
        return demo.nodes.every(function (n) { return n.ready && !n.down; });
    }

    /* booted, and long enough for the csd's to have asked each other what they can run */
    async function cluster_ready() {
        await expect(all_up, 180, "Not every node booted");
        if (!up_since) up_since = performance.now();
        await until(function () { return performance.now() - up_since > DISCOVERY; }, DISCOVERY + 1000);
    }

    function power(n, on) {
        up_since = on ? up_since : 0;
        demo.power(n, on);
    }

    /*
     * End what runs, kill the shadow tasks, remove the pin and clear the
     * screen. A shell that does not answer waits for a program that died
     * with its node; nobody but the power switch gets through to it.
     */
    async function clean(n) {
        demo.send(n, "\x03");
        await sleep(300);
        demo.send(n, "\x03\n");
        await sleep(300);
        var ok = await ask(n, "kill $JOBS 2>/dev/null; kill -9 $(awk '/^shadow:/{print $2}' /proc/dkm) 2>/dev/null; " +
            "killall burn mandel 2>/dev/null; csm node" + n + " del .config.force_node >/dev/null 2>&1; " +
            "JOBS=; ORPHANS=; echo clean-$((40+2)); reset", /clean-42/, 15);
        if (!ok) {
            power(n, false);
            await sleep(300);
            power(n, true);
        }
    }

    async function reset() {
        demo.loss(0);
        demo.placement("");
        ALL.forEach(function (n) { power(n, true); });
        await expect(all_up, 180, "Not every node booted");
        await Promise.all(ALL.map(clean));
        await expect(all_up, 180, "Not every node booted");
        /* a job that was being started when its loop was stopped */
        if (!await until(function () { return !demo.tasks().length; }, 6000))
            await Promise.all(ALL.map(clean));
        await sleep(500);
    }

    /*
     * The use cases: [ what is done, what to look at, where, function ]
     */

    var DISCOVER = ["The nodes find each other",
        "Small dots on the wire: every node announces its load every two seconds.", "cluster", cluster_ready];

    /*
     * Three jobs at any time on each node this is typed on: when one ends the
     * next begins, so a fast computer gets as loaded as a slow one. mandel says
     * where it ran.
     */
    var STREAM = "JOBS=; for j in 1 2 3; do (while true; do mandel -q -i 4000 -r 1; done) & JOBS=\"$JOBS $!\"; done";

    function finished_jobs() {
        return [1, 2, 3].reduce(function (sum, n) {
            return sum + (node(n).text.match(/checksum/g) || []).length;
        }, 0);
    }

    function lowest_load() {
        return demo.nodes.reduce(function (low, n) { return (n.load || 0) < (low.load || 0) ? n : low; });
    }

    function next(n) {
        return n % 5 + 1;
    }

    var COPIES = "for i in 1 2 3 4 5 6; do dcat /tmp/io | md5sum & done; wait; md5sum < /tmp/io; echo copied-$((40+2))";

    function check_copies() {
        var sums = node(1).text.match(/[0-9a-f]{32}/g) || [];
        if (sums.length !== 7 || sums.some(function (s) { return s !== sums[0]; }))
            throw new Error("The seven checksums on node1 do not agree");
    }

    var scenarios = {
        remote: [
            DISCOVER,
            ["node1 is told to use node2",
             "This sets what the “placement” list sets. Without it the least loaded node would be chosen.", "cluster",
             async function () {
                 if (!await ask(1, "csm node1 set .config.force_node node2; csm node1 get .config.force_node",
                                /\n\s*node2\s*\r?\n/, 15))
                     throw new Error("node1 did not accept the placement");
                 demo.placement("node2");
             }],
            ["matrix is started on node1",
             "node2 creates the process; what was started on node1 becomes its shadow task.", "cluster",
             async function () {
                 type(1, "matrix -r 15");
                 await expect(function () { return requests("PROC_GO_REQ", "node1", "node2"); }, 30,
                              "node2 did not start the program");
             }],
            ["Every frame crosses the wire",
             "node2 computes it, node1's shadow task writes it to the console. The background is densest above " +
             "these two nodes. Press Ctrl-C in node1's console and the signal travels to node2.", "cluster",
             async function () {
                 await expect(function () { return requests("SYSCALL_REQ", "node2", "node1") > 40; }, 60,
                              "node2 did not send 40 frames");
             }],
        ],

        ring: [
            DISCOVER,
            ["Every node is told to use the next one",
             "node1 uses node2, node2 uses node3, and so on; node5 uses node1.", "cluster",
             async function () {
                 var ok = await Promise.all(ALL.map(function (n) {
                     return ask(n, "csm node" + n + " set .config.force_node node" + next(n) + "; csm node" + n +
                                " get .config.force_node", new RegExp("\\n\\s*node" + next(n) + "\\s*\\r?\\n"), 15);
                 }));
                 if (ok.indexOf(false) >= 0)
                     throw new Error("node" + (ok.indexOf(false) + 1) + " did not accept the placement");
                 demo.placement("node" + next(+document.getElementById("target").value));
             }],
            ["matrix is started on all five",
             "Each node creates a process for its neighbour, and keeps a shadow task for its own.", "cluster",
             async function () {
                 for (var n = 1; n <= 5; n++) {
                     node(n).text = "";
                     type(n, "matrix -r 15");
                     await expect(function () { return requests("PROC_GO_REQ", "node" + n, "node" + next(n)); }, 30,
                                  "node" + next(n) + " did not start the program of node" + n);
                     /* the program itself says so, once, when it begins */
                     await expect(function () {
                         return node(n).text.indexOf("on node" + next(n) + " (distributed from node" + n + ")") >= 0;
                     }, 30, "The console of node" + n + " does not show the program");
                 }
             }],
            ["Five screens, and none is computed where you see it",
             "The last line in each console names the node that draws it. All five cables are busy, and so is the " +
             "whole background. Ctrl-C in a console ends that one.", "terminals",
             async function () {
                 await expect(function () {
                     return ALL.every(function (n) {
                         return requests("SYSCALL_REQ", "node" + next(n), "node" + n) > 30;
                     });
                 }, 90, "Not every console was drawn from the next node");
             }],
        ],

        network: [
            DISCOVER,
            ["Six programs copy a file on a good network",
             "Each dcat reads node1's file through its shadow task. The queues fill for a moment and drain.",
             "queues-card",
             async function () {
                 if (!await ask(1, "dd if=/dev/urandom of=/tmp/io bs=1k count=128 2>/dev/null; " + COPIES,
                                /copied-42/, 120))
                     throw new Error("The copies did not finish within 120 seconds");
                 check_copies();
             }],
            ["The same again, but every fifth packet is lost",
             "A worker repeats its request until it is answered, and all requests behind it wait.",
             "queues-card",
             async function () {
                 demo.loss(20);
                 node(1).text = "";
                 type(1, COPIES);
                 await expect(function () {
                     return Object.keys(demo.hub.waiting).some(function (k) { return demo.hub.waiting[k].repeats; });
                 }, 40, "No request had to be repeated");
                 await until(function () { return /copied-42/.test(node(1).text); }, 15000);
             }],
            ["The network is repaired",
             "The queues drain, and the copies that were held up finish.", "queues-card",
             async function () {
                 demo.loss(0);
                 await expect(function () { return /copied-42/.test(node(1).text); }, 120, "The copies did not finish");
                 await sleep(2000);
             }],
            ["All seven checksums on node1 agree",
             "Six copies and the original: requests were lost and repeated, but no data was lost or doubled.", "cluster",
             async function () {
                 check_copies();
             }],
        ],

        crash: [
            DISCOVER,
            ["node1, node2 and node3 start more work than they can do",
             "Three mandel at a time on each, and when one ends the next begins. The least loaded node gets it, and it " +
             "reports on the console it was started from where it ran.", "cluster",
             async function () {
                 [1, 2, 3].forEach(function (n) { type(n, STREAM); });
                 await expect(function () {
                     return ALL.every(function (n) {
                         return requests("PROC_GO_REQ", null, "node" + n) || n <= 3 && node(n).load > 0.2;
                     });
                 }, 120, "The work did not reach every node");
             }],
            ["The load rises on all five",
             "Watch the load bars, and how many programs each node runs for others.", "cluster",
             async function () {
                 await expect(function () {
                     var low = lowest_load();
                     say_text.textContent = "Watch the load bars, and how many programs each node runs for others. Goal: " +
                         LOADED.toFixed(2) + " on each; the lowest is " + low.name + " with " + (low.load || 0).toFixed(2) + ".";
                     return low.load >= LOADED;
                 }, 180, "The load did not reach " + LOADED + " on every node");
             }],
            ["node4 and node5 crash in the middle of it",
             "No goodbye. Shadow tasks on the other nodes now wait for programs that no longer exist.", "cluster",
             async function () {
                 for (var n = 4; n <= 5; n++) {
                     var name = "node" + n;
                     await expect(function () { return hosted(name) > 0; }, 90, name + " was given no program");
                     power(n, false);
                 }
                 await expect(function () { return orphans() >= 2; }, 5, "No shadow task was left waiting");
                 await sleep(5000);
             }],
            ["The others notice the silence",
             "After ten seconds without an announcement they drop both nodes. The stream of jobs goes on among the " +
             "three that are left.", "cluster",
             async function () {
                 for (var n = 1; n <= 3; n++) {
                     for (var tries = 0; ; tries++) {
                         var known = await ask(n, "echo alive: $(csm node" + n + " ls .alive)", /alive: node[^\n]*\n/, 10);
                         var list = /alive: (node[^\n]*)\n/.exec(node(n).text);
                         if (known && !/node[45]/.test(list[1])) break;
                         if (tries > 15) throw new Error("node" + n + " still believes the crashed nodes are alive");
                         await sleep(2000);
                     }
                     /* from here on no new program goes there: whoever waits for them now is an orphan */
                     type(n, "ORPHANS=$(awk '/^shadow:.*node[45]:/{print $2}' /proc/dkm)");
                 }
                 var before = finished_jobs();
                 await expect(function () { return finished_jobs() >= before + 3; }, 60,
                              "The remaining nodes did not finish three more jobs");
             }],
            ["node4 and node5 are switched on again",
             "A cold boot: they come back empty. As soon as they announce themselves, the others give them work again.",
             "cluster",
             async function () {
                 power(4, true);
                 power(5, true);
                 await expect(all_up, 90, "The crashed nodes did not boot");
                 up_since = performance.now();
                 await expect(function () { return hosted("node4") && hosted("node5"); }, 90,
                              "The restarted nodes were given no work");
             }],
            ["The orphaned shadow tasks are removed",
             "They would wait forever, so each node is told to kill -9 its own. The jobs that waited for them go on.", "cluster",
             async function () {
                 [1, 2, 3].forEach(function (n) { type(n, "kill -9 $ORPHANS"); });
                 await expect(function () { return !orphans(); }, 60, "Some orphans were not removed");
             }],
            ["The stream of jobs is stopped",
             "What still runs finishes, on the restarted nodes as well. Only what ran on them when they crashed was lost.",
             "cluster",
             async function () {
                 [1, 2, 3].forEach(function (n) { type(n, "kill $JOBS"); });
                 await expect(function () { return !demo.tasks().length; }, 90, "Some programs did not finish");
             }],
        ],
    };

    /*
     * Running one
     */

    function say(state, title, text) {
        status.hidden = false;
        status.dataset.state = state;
        say_title.textContent = title;
        say_text.textContent = text || "";
    }

    function mark(card, at) {
        card.querySelectorAll("li").forEach(function (li, i) {
            li.className = i < at ? "done" : (i === at ? "now" : "");
        });
    }

    function idle() {
        cards.forEach(function (c) {
            c.classList.remove("running");
            mark(c, -1);
        });
    }

    function look(id) {
        if (follow && !document.body.classList.contains("reading"))
            document.getElementById(id).scrollIntoView({ behavior: "smooth", block: "start" });
    }

    async function start(card) {
        var steps = scenarios[card.dataset.scenario], at = 0;
        run++;
        idle();
        card.classList.add("running");
        follow = true;
        try {
            say("running", "Resetting the cluster", "Whatever ran before is stopped.");
            look("cluster");
            /* the bad network is there to try the queue settings; the others are not about them */
            if (card.dataset.scenario !== "network") demo.queues();
            await reset();
            for (at = 0; at < steps.length; at++) {
                mark(card, at);
                say("running", (at + 1) + " of " + steps.length + ": " + steps[at][0] + ".", steps[at][1]);
                look(steps[at][2]);
                seen = [];
                await steps[at][3]();
                /* leave time to read, however fast it went */
                if (at) await sleep(3500);
            }
            mark(card, at);
            say("done", "Done: " + steps[at - 1][0] + ".", steps[at - 1][1]);
        } catch (e) {
            if (e === CANCELLED) return;
            say("failed", "Stopped: " + e.message + ".", "The consoles are as the use case left them. Reset and run it again.");
        }
    }

    async function stop() {
        run++;
        idle();
        try {
            say("running", "Resetting the cluster", "");
            await reset();
            status.hidden = true;
            status.dataset.state = "";
        } catch (e) {
            if (e !== CANCELLED) say("failed", "The reset failed: " + e.message + ".", "Reload the page.");
        }
    }

    cards.forEach(function (card) {
        scenarios[card.dataset.scenario].forEach(function (step) {
            var li = document.createElement("li");
            li.textContent = step[0];
            card.querySelector("ol").appendChild(li);
        });
        card.querySelector("button").addEventListener("click", function () { start(card); });
    });
    document.getElementById("stop-scenario").addEventListener("click", stop);
    /* the address after the # belongs to the tabs */
    document.querySelectorAll("[data-scroll]").forEach(function (a) {
        a.addEventListener("click", function (e) {
            e.preventDefault();
            document.querySelector(a.getAttribute("href")).scrollIntoView({ behavior: "smooth", block: "start" });
        });
    });
    ["wheel", "touchmove"].forEach(function (what) {
        window.addEventListener(what, function () { follow = false; }, { passive: true });
    });

    /* what stays on top covers what is scrolled to: the style sheet needs its height */
    var controls = document.querySelector(".controls");
    new ResizeObserver(function () {
        document.documentElement.style.setProperty("--controls-height", controls.offsetHeight + "px");
    }).observe(controls);

    setInterval(function () {
        if (!all_up()) up_since = 0;        /* somebody pressed crash, too */
        else if (!up_since) up_since = performance.now();
        if (demo.nodes[0].ready)
            cards.forEach(function (c) { c.querySelector("button").disabled = false; });
    }, 500);
})();
