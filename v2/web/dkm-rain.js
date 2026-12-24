// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * dkm-rain.js: green falling symbols behind the page, busier with the cluster.
 *
 * The window is divided into one band per node, node1 on the left. Something
 * falls in it as long as the node lives. The more its kernel says to the
 * others and the more it computes, the more columns join in, the more drops
 * there are in each, and the brighter and faster they fall; the band of a
 * crashed node goes dark. dkm-demo.js calls DkmRain.show() once a second with
 * the requests and responses each ikcd has sent per second, and with the
 * loads from the hello packets.
 *
 * Drawn on one fixed canvas some ten times per second, so it takes next to
 * nothing from the emulators that share the page's thread. People who ask
 * their system for reduced motion get a still picture.
 */
(function () {
    "use strict";

    var GREEN = [40, 200, 110], HEAD = [190, 255, 215];
    var SYMBOLS = "01<>[]{}/\\|=+-*#%&$@:;.dkmctl".split("").concat(
        "ｱｲｳｴｵｶｷｸｹｺｻｼｽｾｿﾀﾁﾂﾃﾄﾅﾆﾇﾈﾉﾊﾋﾌﾍﾎﾏﾐﾑﾒﾓﾔﾕﾖﾗﾘﾙﾚﾛﾜﾝ".split(""));
    var CELL = 18;              /* px per symbol */
    var INTERVAL = 90;          /* ms between steps */
    var NODES = 5;
    var BUSY = 40;              /* packets/s at which a band is at its fullest */
    var LOADED = 1;             /* load average at which it is, too */
    var QUIET = 0.3;            /* how busy a band looks when its node says nothing */
    var DROPS = 4;              /* most drops in one column */

    var canvas = document.createElement("canvas");
    canvas.id = "rain";
    canvas.setAttribute("aria-hidden", "true");
    document.body.insertBefore(canvas, document.body.firstChild);
    var ctx = canvas.getContext("2d");
    var columns = [], level = [], target = [], surface_colour = surface();
    var still = window.matchMedia && window.matchMedia("(prefers-reduced-motion: reduce)").matches;

    for (var n = 0; n < NODES; n++) level[n] = target[n] = 0;

    function surface() {
        return getComputedStyle(document.documentElement).getPropertyValue("--surface-0").trim() || "#111";
    }

    function rows() {
        return Math.ceil(window.innerHeight / CELL);
    }

    /* the first one always falls, the others only from some level on */
    function drops() {
        var list = [], d;
        for (d = 0; d < DROPS; d++)
            list.push({ y: Math.random() * rows(), last: "", rank: d ? (d - 1 + Math.random()) / (DROPS - 1) - 0.1 : 0 });
        return list;
    }

    /* a colour, so much of it, on the ground of the page */
    function shade(rgb, part) {
        return "rgb(" + rgb.map(function (v) { return Math.round(12 + (v - 12) * part); }).join() + ")";
    }

    function resize() {
        var ratio = Math.min(window.devicePixelRatio || 1, 2);
        canvas.width = Math.floor(window.innerWidth * ratio);
        canvas.height = Math.floor(window.innerHeight * ratio);
        ctx.setTransform(ratio, 0, 0, ratio, 0, 0);
        columns = [];
        /* spread over the whole height, so that it rains from the start */
        for (var i = 0; i < Math.ceil(window.innerWidth / CELL); i++)
            columns.push({ rank: Math.random(), pace: 0.7 + 0.6 * Math.random(), drops: drops() });
        ctx.fillStyle = surface_colour;
        ctx.fillRect(0, 0, window.innerWidth, window.innerHeight);
    }

    /* from QUIET to 1; the level of a restarted node gets to 0 from below */
    function look(n) {
        return QUIET + (1 - QUIET) * Math.max(0, level[n]);
    }

    /* a symbol in place of what is still to be seen there */
    function put(symbol, x, y, colour) {
        ctx.fillStyle = surface_colour;
        ctx.fillRect(x - 3, (y - 1) * CELL + 4, CELL, CELL);
        ctx.fillStyle = colour;
        ctx.fillText(symbol, x, y * CELL);
    }

    /* let a drop fall by so many rows: a bright symbol in front, green ones behind it */
    function fall(drop, x, by, a, green, head) {
        var y = Math.floor(drop.y), end;
        drop.y += by;
        end = Math.floor(drop.y);
        if (y === end) return;
        if (drop.last) put(drop.last, x, y, green);
        while (++y <= end) {
            drop.last = SYMBOLS[Math.floor(Math.random() * SYMBOLS.length)];
            put(drop.last, x, y, y === end ? head : green);
        }
        if (drop.y > rows() && Math.random() < 0.15 + 0.3 * a) {
            drop.y = -Math.random() * (16 - 10 * a);
            drop.last = "";
        }
    }

    /* one step; "time" is how many intervals have gone by: the emulators often hold up the timer */
    function step(time) {
        var i, n, c, a, green = [], head = [];
        for (n = 0; n < NODES; n++) {
            level[n] += (target[n] - level[n]) * (1 - Math.pow(0.92, time));    /* no jumps */
            a = look(n);
            green[n] = shade(GREEN, 0.5 + 0.5 * a);
            head[n] = shade(HEAD, 0.45 + 0.55 * a);
        }
        /* fade what is there towards the page background: that is the trail */
        ctx.globalAlpha = 1 - Math.pow(0.9, time);
        ctx.fillStyle = surface_colour;
        ctx.fillRect(0, 0, window.innerWidth, window.innerHeight);
        ctx.globalAlpha = 1;
        /* rounding would take it a little below the background: put() would show as boxes */
        ctx.globalCompositeOperation = "lighten";
        ctx.fillRect(0, 0, window.innerWidth, window.innerHeight);
        ctx.globalCompositeOperation = "source-over";
        ctx.font = "14px ui-monospace, Menlo, Consolas, monospace";
        for (i = 0; i < columns.length; i++) {
            c = columns[i];
            n = Math.min(NODES - 1, Math.floor(i * NODES / columns.length));
            if (level[n] < -0.05) continue;                 /* crashed: what is left fades out */
            a = look(n);
            if (c.rank > 0.75 + 0.25 * a) continue;
            c.drops.forEach(function (d) {
                if (d.rank <= a) fall(d, i * CELL + 3, time * c.pace * (0.7 + 0.7 * a), a, green[n], head[n]);
            });
        }
    }

    window.DkmRain = {
        level: level,
        /* packets per second and load of node1..; negative packets for a crashed
         * one, no load before its first hello */
        show: function (packets, loads) {
            var i, talk, work;
            for (i = 0; i < packets.length && i < NODES; i++) {
                talk = Math.min(1, Math.log(1 + Math.max(0, packets[i])) / Math.log(1 + BUSY));
                work = Math.min(1, Math.log(1 + 4 * (loads[i] || 0) / LOADED) / Math.log(5));
                /* each adds to the other, and neither is needed for a full band */
                target[i] = packets[i] < 0 ? -1 : 1 - (1 - talk) * (1 - work);
            }
        },
    };

    window.addEventListener("resize", function () {
        resize();
        if (still) for (var i = 0; i < 60; i++) step(1);
    });
    resize();
    if (still) {
        for (var i = 0; i < 60; i++) step(1);
    } else {
        var before = performance.now();
        setInterval(function () {
            var now = performance.now(), time = Math.min(5, (now - before) / INTERVAL);
            before = now;
            if (!document.hidden) step(time);
        }, INTERVAL);
    }
})();
