#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Turn the two theses into what web/ shows them from.

For each one: a vector picture of every page (web/thesis/<id>/pNN.svg) and an
index, web/thesis/<id>.json, with the page size, the table of contents and
the lines of text with their positions, so that the text can be searched and
selected on top of the picture.

The PDF of 1999 has bitmap fonts without a usable encoding: browsers lose the
smallest dots, and there is no text in it. dvips noted in the PostScript file
which font each one was, so pkfix can put the outlines of the same fonts
(cm-super) in their place. Nothing moves on the page by that.

Needs poppler-utils, ghostscript, pkfix (texlive-extra-utils), cm-super and
pypdf:  uv run --with pypdf scripts/thesis-pages.py
Run it again after typesetting the thesis, and commit the result.
"""
import json
import re
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from xml.etree import ElementTree

from pypdf import PdfReader

V2 = Path(__file__).resolve().parent.parent
OUT = V2 / "web" / "thesis"

# The report of 1999 has no bookmarks: the chapters and sections of its
# table of contents (printed page numbers are the PDF's).
TOC_1999 = [
    (0, "1 Definition von Begriffen", 4),
    (0, "2 Zusammenfassung", 5),
    (0, "3 Definition des Grundsystems", 6),
    (1, "3.1 Software", 6), (1, "3.2 Hardware", 6),
    (0, "4 Einführung", 7),
    (1, "4.1 Einleitung", 7), (1, "4.2 UNIX / LINUX", 8),
    (1, "4.3 Erweiterungen", 9), (1, "4.4 DKM", 9),
    (0, "5 Grobkonzept der Implementationsstufen", 10),
    (1, "5.1 Erste Stufe: Systeminformationen austauschen", 10),
    (1, "5.2 Zweite Stufe: Kommunikation zwischen den Kerneln", 12),
    (1, "5.3 Dritte Stufe: Systemcalls verteilter Prozesse", 13),
    (0, "6 Design und Implementierung des Systems", 13),
    (1, "6.1 Allgemeine Übersicht", 13),
    (1, "6.2 Capability and System Information Daemon (csd)", 15),
    (1, "6.3 Inter Kernel Communication Daemon (ikcd)", 28),
    (1, "6.4 Systemcalls und Verteilung von Prozessen", 40),
    (0, "7 Definition der Kernerweiterungen", 46),
    (0, "8 Implementierungsübersicht", 53),
    (0, "9 Funktionstests", 55),
    (0, "10 Software und Installationsanleitung", 55),
    (0, "11 Erfahrungsbericht", 56),
]


def outline(reader):
    toc = []

    def walk(items, depth):
        for item in items:
            if isinstance(item, list):
                walk(item, depth + 1)
            elif depth < 2:
                toc.append((depth, item.title,
                            reader.get_destination_page_number(item) + 1))

    walk(reader.outline, 0)
    return toc


def outline_fonts(ps, directory):
    """The PostScript file of 1999 as a PDF with outline fonts."""
    clean, fixed, pdf = (directory / f for f in ("in.ps", "fixed.ps", "out.pdf"))
    # a checkout may have CRLF line endings
    clean.write_bytes(ps.read_bytes().replace(b"\r\n", b"\n"))
    subprocess.run(["pkfix", str(clean), str(fixed)], check=True,
                   stdout=subprocess.DEVNULL)
    subprocess.run(["gs", "-q", "-dSAFER", "-dBATCH", "-dNOPAUSE",
                    "-sDEVICE=pdfwrite", "-dPDFSETTINGS=/prepress",
                    "-sPAPERSIZE=a4", f"-sOutputFile={pdf}", str(fixed)],
                   check=True)
    return pdf


def lines_of(pdf):
    """Per page, [x, y, width, height, text] of every line, in points."""
    xml = subprocess.run(["pdftotext", "-bbox-layout", str(pdf), "-"],
                         check=True, capture_output=True, text=True).stdout
    xml = re.sub(r"[\x00-\x08\x0b\x0c\x0e-\x1f]", "", xml)
    ns = {"x": "http://www.w3.org/1999/xhtml"}
    pages = []
    for page in ElementTree.fromstring(xml).iterfind(".//x:page", ns):
        lines = []
        for line in page.iterfind(".//x:line", ns):
            x0, y0, x1, y1 = (float(line.get(k))
                              for k in ("xMin", "yMin", "xMax", "yMax"))
            text = " ".join(w.text or "" for w in line.iterfind("x:word", ns))
            lines.append([round(x0, 1), round(y0, 1), round(x1 - x0, 1),
                          round(y1 - y0, 1), text])
        pages.append(lines)
    return pages


def build(name, pdf, toc=None):
    reader = PdfReader(pdf)
    box = reader.pages[0].mediabox
    directory = OUT / name
    directory.mkdir(parents=True, exist_ok=True)
    for old in directory.glob("*.svg"):
        old.unlink()

    def draw(n):
        subprocess.run(["pdftocairo", "-svg", "-f", str(n), "-l", str(n),
                        str(pdf), str(directory / f"p{n:02d}.svg")], check=True)

    with ThreadPoolExecutor(4) as pool:
        list(pool.map(draw, range(1, len(reader.pages) + 1)))
    index = {
        "pages": len(reader.pages),
        "width": round(float(box.width), 1),
        "height": round(float(box.height), 1),
        "toc": toc or outline(reader),
        "text": lines_of(pdf),
    }
    (OUT / f"{name}.json").write_text(
        json.dumps(index, ensure_ascii=False, separators=(",", ":")) + "\n",
        encoding="utf-8")
    print(f"{name}: {len(reader.pages)} pages")


build("2026", V2 / "thesis" / "dkm-2026.pdf")
with tempfile.TemporaryDirectory() as tmp:
    build("1999", outline_fonts(V2.parent / "DKM_Technischer_Bericht.ps", Path(tmp)),
          toc=TOC_1999)
