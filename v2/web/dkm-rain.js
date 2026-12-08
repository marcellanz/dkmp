// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * dkm-rain.js: a quiet background of falling symbols behind the page.
 *
 * Drawn on one fixed canvas at a few frames per second, so it takes next to
 * nothing from the three emulators that share the page's thread. The colour
 * is chosen with the buttons in the page (data-rain="green|blue|red|off")
 * and remembered. People who ask their system for reduced motion get a
 * still picture.
 */
(function () {
    "use strict";

    var COLOURS = {
        green: [40, 200, 110],
        blue: [70, 150, 255],
        red: [240, 80, 80],
    };
    var SYMBOLS = "01<>[]{}/\\|=+-*#%&$@:;.dkmctl".split("").concat(
        "ｱｲｳｴｵｶｷｸｹｺｻｼｽｾｿﾀﾁﾂﾃﾄﾅﾆﾇﾈﾉﾊﾋﾌﾍﾎﾏﾐﾑﾒﾓﾔﾕﾖﾗﾘﾙﾚﾛﾜﾝ".split(""));
    var CELL = 18;              /* px per symbol */
    var INTERVAL = 90;          /* ms between steps */

    var canvas = document.createElement("canvas");
    canvas.id = "rain";
    canvas.setAttribute("aria-hidden", "true");
    document.body.insertBefore(canvas, document.body.firstChild);
    var ctx = canvas.getContext("2d");
    var drops = [], colour = "green", timer = null;
    var still = window.matchMedia && window.matchMedia("(prefers-reduced-motion: reduce)").matches;

    function surface() {
        return getComputedStyle(document.documentElement).getPropertyValue("--surface-0").trim() || "#111";
    }

    function resize() {
        var ratio = Math.min(window.devicePixelRatio || 1, 2);
        canvas.width = Math.floor(window.innerWidth * ratio);
        canvas.height = Math.floor(window.innerHeight * ratio);
        ctx.setTransform(ratio, 0, 0, ratio, 0, 0);
        var columns = Math.ceil(window.innerWidth / CELL);
        drops = [];
        for (var i = 0; i < columns; i++)
            drops.push(Math.floor(Math.random() * -60));
        ctx.fillStyle = surface();
        ctx.fillRect(0, 0, window.innerWidth, window.innerHeight);
    }

    function step() {
        var rgb = COLOURS[colour], h = window.innerHeight;
        /* fade what is there towards the page background: that is the trail */
        ctx.globalAlpha = 0.14;
        ctx.fillStyle = surface();
        ctx.fillRect(0, 0, window.innerWidth, h);
        ctx.globalAlpha = 1;
        ctx.font = "14px ui-monospace, Menlo, Consolas, monospace";
        for (var i = 0; i < drops.length; i++) {
            var y = drops[i] * CELL;
            if (y > 0) {
                ctx.fillStyle = "rgba(" + rgb[0] + "," + rgb[1] + "," + rgb[2] + ",0.55)";
                ctx.fillText(SYMBOLS[Math.floor(Math.random() * SYMBOLS.length)], i * CELL + 3, y);
            }
            drops[i]++;
            if (y > h && Math.random() > 0.96)
                drops[i] = Math.floor(Math.random() * -30);
        }
    }

    function start() {
        stop();
        if (colour === "off") {
            canvas.style.display = "none";
            return;
        }
        canvas.style.display = "";
        resize();
        if (still) {
            for (var i = 0; i < 60; i++) step();
            return;
        }
        timer = setInterval(function () {
            if (!document.hidden) step();
        }, INTERVAL);
    }

    function stop() {
        if (timer) clearInterval(timer);
        timer = null;
    }

    function choose(name) {
        colour = COLOURS[name] || name === "off" ? name : "green";
        try { localStorage.setItem("dkm-rain", colour); } catch (e) { /* private mode */ }
        var buttons = document.querySelectorAll("[data-rain]");
        for (var i = 0; i < buttons.length; i++)
            buttons[i].setAttribute("aria-pressed", buttons[i].getAttribute("data-rain") === colour);
        start();
    }

    document.addEventListener("click", function (e) {
        var b = e.target.closest ? e.target.closest("[data-rain]") : null;
        if (b) choose(b.getAttribute("data-rain"));
    });
    window.addEventListener("resize", function () {
        if (colour !== "off") start();
    });

    var saved = null;
    try { saved = localStorage.getItem("dkm-rain"); } catch (e) { /* private mode */ }
    choose(saved || "green");
})();
