// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * dkm-rain.js: green falling symbols behind the page, as busy as the network.
 *
 * The window is divided into one band per node, node1 on the left. The more
 * its kernel says to the others, the more columns of its band are alive, and
 * the brighter and faster they fall; the band of a crashed node goes dark.
 * dkm-demo.js calls DkmRain.rates() once a second with the requests and
 * responses each ikcd has sent per second.
 *
 * Drawn on one fixed canvas at a few frames per second, so it takes next to
 * nothing from the emulators that share the page's thread. People who ask
 * their system for reduced motion get a still picture.
 */
(function () {
    "use strict";

    var RGB = "40,200,110";
    var SYMBOLS = "01<>[]{}/\\|=+-*#%&$@:;.dkmctl".split("").concat(
        "ｱｲｳｴｵｶｷｸｹｺｻｼｽｾｿﾀﾁﾂﾃﾄﾅﾆﾇﾈﾉﾊﾋﾌﾍﾎﾏﾐﾑﾒﾓﾔﾕﾖﾗﾘﾙﾚﾛﾜﾝ".split(""));
    var CELL = 18;              /* px per symbol */
    var INTERVAL = 90;          /* ms between steps */
    var NODES = 5;
    var BUSY = 40;              /* packets/s at which a band is at its fullest */

    var canvas = document.createElement("canvas");
    canvas.id = "rain";
    canvas.setAttribute("aria-hidden", "true");
    document.body.insertBefore(canvas, document.body.firstChild);
    var ctx = canvas.getContext("2d");
    var columns = [], level = [], target = [];
    var still = window.matchMedia && window.matchMedia("(prefers-reduced-motion: reduce)").matches;

    for (var n = 0; n < NODES; n++) level[n] = target[n] = 0;

    function surface() {
        return getComputedStyle(document.documentElement).getPropertyValue("--surface-0").trim() || "#111";
    }

    function resize() {
        var ratio = Math.min(window.devicePixelRatio || 1, 2);
        canvas.width = Math.floor(window.innerWidth * ratio);
        canvas.height = Math.floor(window.innerHeight * ratio);
        ctx.setTransform(ratio, 0, 0, ratio, 0, 0);
        columns = [];
        for (var i = 0; i < Math.ceil(window.innerWidth / CELL); i++)
            columns.push({ y: Math.floor(Math.random() * -60), rank: Math.random() });
        ctx.fillStyle = surface();
        ctx.fillRect(0, 0, window.innerWidth, window.innerHeight);
    }

    function step() {
        var h = window.innerHeight, i, n, c, a;
        for (n = 0; n < NODES; n++)
            level[n] += (target[n] - level[n]) * 0.08;      /* no jumps */
        /* fade what is there towards the page background: that is the trail */
        ctx.globalAlpha = 0.14;
        ctx.fillStyle = surface();
        ctx.fillRect(0, 0, window.innerWidth, h);
        ctx.globalAlpha = 1;
        ctx.font = "14px ui-monospace, Menlo, Consolas, monospace";
        for (i = 0; i < columns.length; i++) {
            c = columns[i];
            a = level[Math.min(NODES - 1, Math.floor(i * NODES / columns.length))];
            /* a quiet node has few columns; a column that dies fades out */
            if (a < 0 || c.rank > 0.2 + 0.8 * a) continue;
            if (c.y > 0) {
                ctx.fillStyle = "rgba(" + RGB + "," + (0.25 + 0.75 * a).toFixed(2) + ")";
                ctx.fillText(SYMBOLS[Math.floor(Math.random() * SYMBOLS.length)], i * CELL + 3, c.y * CELL);
            }
            c.y += Math.random() < 0.5 + a / 2 ? 1 : 0;
            if (c.y * CELL > h && Math.random() > 0.96 - 0.3 * a)
                c.y = Math.floor(Math.random() * -30);
        }
    }

    window.DkmRain = {
        level: level,
        /* packets per second of node1.., a negative number for a crashed one */
        rates: function (list) {
            for (var i = 0; i < list.length && i < NODES; i++)
                target[i] = list[i] < 0 ? -1 :
                    Math.min(1, Math.log(1 + list[i]) / Math.log(1 + BUSY));
        },
    };

    window.addEventListener("resize", function () {
        resize();
        if (still) for (var i = 0; i < 60; i++) step();
    });
    resize();
    if (still) {
        for (var i = 0; i < 60; i++) step();
    } else {
        setInterval(function () {
            if (!document.hidden && !document.body.classList.contains("reading")) step();
        }, INTERVAL);
    }
})();
