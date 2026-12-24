// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * dkm-reader.js: the tabs at the top, and the two theses to read in the page.
 *
 * The address chooses: #simulator, #thesis-2026, #thesis-1999, and
 * #thesis-2026/p12 for a page. A thesis is loaded when it is first opened,
 * from what scripts/thesis-pages.py wrote into thesis/. The simulator keeps
 * running behind it. Every other fragment (#wire ...) belongs to the
 * simulator.
 */
(function () {
    "use strict";

    var loaded = {}, place = {}, open = "simulator";

    function el(tag, attrs, text) {
        var e = document.createElement(tag);
        for (var k in attrs || {}) e.setAttribute(k, attrs[k]);
        if (text !== undefined) e.textContent = text;
        return e;
    }

    function pad(n) {
        return (n < 10 ? "0" : "") + n;
    }

    function fill(box, index) {
        var id = box.id, year = box.getAttribute("data-thesis");
        var toc = el("nav", { "class": "toc", "aria-label": "Contents" });
        toc.appendChild(el("h2", {}, "Contents"));
        index.toc.forEach(function (t) {
            toc.appendChild(el("a", { "class": "d" + t[0], href: "#" + id + "/p" + t[2] }, t[1]));
        });
        var sheets = el("div", { "class": "sheets" }), fit = [];
        for (var n = 1; n <= index.pages; n++) {
            var sheet = el("div", { "class": "sheet", id: id + "-p" + n,
                                    style: "aspect-ratio:" + index.width + "/" + index.height });
            sheet.appendChild(el("img", { src: "thesis/" + year + "/p" + pad(n) + ".svg", loading: "lazy",
                                          alt: "page " + n }));
            (index.text ? index.text[n - 1] : []).forEach(function (l) {
                var span = el("span", { style:
                    "left:" + (100 * l[0] / index.width) + "%;top:" + (100 * l[1] / index.height) + "%;" +
                    "font-size:" + (100 * l[3] * 0.9 / index.width) + "cqw" }, l[4]);
                sheet.appendChild(span);
                fit.push([span, l[2] / index.width]);
            });
            sheets.appendChild(sheet);
        }
        box.appendChild(toc);
        box.appendChild(sheets);
        return function () {
            /* stretch each line to its width in the picture */
            var widths = fit.map(function (f) { return f[0].offsetWidth; });
            fit.forEach(function (f, i) {
                var want = f[1] * f[0].parentNode.clientWidth;
                if (widths[i]) f[0].style.transform = "scaleX(" + (want / widths[i]) + ")";
            });
        };
    }

    function load(box) {
        if (!loaded[box.id]) {
            loaded[box.id] = fetch("thesis/" + box.getAttribute("data-thesis") + ".json")
                .then(function (r) {
                    if (!r.ok) throw new Error(r.status);
                    return r.json();
                })
                .then(function (index) {
                    var stretch = fill(box, index);
                    window.addEventListener("resize", stretch);
                    return stretch;
                })
                .catch(function (e) {
                    delete loaded[box.id];
                    box.textContent = "The thesis could not be loaded (" + e.message + ").";
                    return function () {};
                });
        }
        return loaded[box.id];
    }

    function show() {
        var m = /^#(thesis-\d+)(?:\/p(\d+))?$/.exec(location.hash);
        var tab = m ? m[1] : "simulator";
        var links = document.querySelectorAll(".tabs a");
        for (var i = 0; i < links.length; i++) {
            var name = links[i].getAttribute("data-tab");
            if (name === tab) links[i].setAttribute("aria-current", "page");
            else links[i].removeAttribute("aria-current");
            document.getElementById(name).hidden = name !== tab;
        }
        document.body.classList.toggle("reading", !!m);
        var changed = tab !== open, back_to = place[tab] || 0;     /* before the switch moves it */
        open = tab;
        if (!m) {
            /* back to where one was; a fragment such as #wire is the browser's business */
            if (changed && /^#?(simulator)?$/.test(location.hash)) window.scrollTo(0, back_to);
            return;
        }
        load(document.getElementById(tab)).then(function (stretch) {
            stretch();
            var page = m[2] && document.getElementById(tab + "-p" + m[2]);
            if (page) page.scrollIntoView();
            else window.scrollTo(0, back_to);
        });
    }

    /* each tab keeps its own scroll position */
    window.addEventListener("scroll", function () {
        if (!document.getElementById(open).hidden) place[open] = window.scrollY;
    }, { passive: true });
    window.addEventListener("hashchange", show);
    show();
})();
