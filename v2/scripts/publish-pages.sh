#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Publish the browser demo to GitHub Pages: push the source branch (the site
# links to it for the GPL sources) and replace the branch gh-pages with the
# committed contents of web/. The working tree and the index are not touched.
#
#   publish-pages.sh [remote]          push both branches
#   publish-pages.sh --build <dir>     only write the site to an empty <dir>
set -eu
cd "$(dirname "$0")/.."
SRC=v2-linux-7.4

build() {
    git -C .. archive HEAD:v2/web | tar -x -C "$1"
    rm -r "$1/test"
    rm "$1"/screenshot*.png
    git show HEAD:v2/NOTICE > "$1/NOTICE"
    git show HEAD:v2/LICENSE > "$1/LICENSE"
    touch "$1/.nojekyll"
}

if [ "${1:-}" = --build ]; then
    build "$2"
    exit
fi

REMOTE=${1:-origin}
URL=$(git remote get-url "$REMOTE")
if [ "$(git rev-parse HEAD)" != "$(git rev-parse "$SRC")" ]; then
    echo "check out $SRC first" >&2
    exit 1
fi
SITE=$(mktemp -d)
trap 'rm -rf "$SITE"' EXIT
build "$SITE"
NAME=$(git config user.name || git log -1 --format=%an)
EMAIL=$(git config user.email || git log -1 --format=%ae)
REV=$(git rev-parse --short HEAD)

git push "$REMOTE" "$SRC"
git -C "$SITE" init -q -b gh-pages
git -C "$SITE" add -A
git -C "$SITE" -c user.name="$NAME" -c user.email="$EMAIL" commit -q -m "DKM browser demo, built from $REV"
git -C "$SITE" push --force "$URL" gh-pages

echo
echo "Pushed. In a minute or two: https://marcellanz.github.io/dkmp/"
echo "If that stays 404: Settings > Pages > Deploy from a branch > gh-pages, / (root)"
echo "  https://github.com/marcellanz/dkmp/settings/pages"
