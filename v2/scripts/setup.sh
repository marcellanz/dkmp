#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# One-time setup of a build machine (written for the sbx sandbox: Debian 13
# on arm64, no KVM). Installs the tools, fetches the C library and busybox
# for the guest, and prepares a kernel tree with the DKM patch.
#
#   setup.sh [path to a linux git repository]
#
# The kernel source is cloned from the given repository (default: ../../../linux
# next to the dkmp repository) into $DKM_KSRC. A clone is used on purpose:
# the build needs LF line endings and a case-sensitive file system, which a
# checkout on a Mac may not have.
set -e

V2=$(cd "$(dirname "$0")/.." && pwd)
KGIT=${1:-$V2/../../linux}
KSRC=${DKM_KSRC:-/home/agent/src/linux}
OUT=${DKM_BUILD:-/home/agent/build}
TOOLS=${DKM_TOOLS:-/home/agent/tools}
KBASE=${DKM_KBASE:-36727e33dc6a7655d52370afb22696a0b418d70c}
MUSL_DEB=pool/main/m/musl/musl-dev_1.2.5-3.1~deb13u1_i386.deb

mkdir -p "$OUT" "$TOOLS/bin"

echo "== packages"
sudo apt-get update -qq
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
	gcc libc6-dev gcc-i686-linux-gnu binutils-i686-linux-gnu make bc bison flex \
	cpio xz-utils file ca-certificates curl git python3 qemu-system-x86 nodejs

echo "== musl for i386 (static user space)"
if [ ! -f "$TOOLS/musl-gcc.specs" ]; then
	curl -fsSL -o "$TOOLS/musl-dev_i386.deb" "https://deb.debian.org/debian/$MUSL_DEB"
	rm -rf "$TOOLS/musl-i386"
	mkdir -p "$TOOLS/musl-i386"
	dpkg-deb -x "$TOOLS/musl-dev_i386.deb" "$TOOLS/musl-i386"
	M=$TOOLS/musl-i386/usr
	sed "s#/usr/include/i386-linux-musl#$M/include/i386-linux-musl#g; \
	     s#/usr/lib/i386-linux-musl#$M/lib/i386-linux-musl#g" \
		"$M/lib/i386-linux-musl/musl-gcc.specs" > "$TOOLS/musl-gcc.specs"
	printf '#!/bin/sh\nexec i686-linux-gnu-gcc "$@" -specs %s\n' "$TOOLS/musl-gcc.specs" \
		> "$TOOLS/bin/i686-musl-gcc"
	chmod +x "$TOOLS/bin/i686-musl-gcc"
fi

echo "== busybox (static i686)"
if [ ! -x "$TOOLS/busybox-i686" ]; then
	curl -fsSL -o "$TOOLS/busybox-i686" \
		https://busybox.net/downloads/binaries/1.35.0-i686-linux-musl/busybox
	chmod +x "$TOOLS/busybox-i686"
fi

echo "== kernel source with the DKM patch"
if [ ! -d "$KSRC/.git" ]; then
	mkdir -p "$(dirname "$KSRC")"
	git clone -q --no-hardlinks -c core.autocrlf=false "file://$(cd "$KGIT" && pwd)/.git" "$KSRC"
	git -C "$KSRC" config core.autocrlf false
	git -C "$KSRC" checkout -q "$KBASE"
	git -C "$KSRC" apply "$V2/kernel/linux-7.4_dkm.patch"
fi

echo "== emulator for the browser demo"
VENDOR=$V2/web/vendor
if [ ! -f "$VENDOR/v86/v86.wasm" ]; then
	mkdir -p "$VENDOR/v86" "$VENDOR/bios" "$VENDOR/xterm"
	for f in build/libv86.js build/v86.wasm LICENSE; do
		curl -fsSL -o "$VENDOR/v86/$(basename $f)" "https://unpkg.com/v86@0.5.494/$f"
	done
	for f in seabios.bin vgabios.bin; do
		curl -fsSL -o "$VENDOR/bios/$f" \
			"https://raw.githubusercontent.com/copy/v86/master/bios/$f"
	done
	for f in lib/xterm.js css/xterm.css LICENSE; do
		curl -fsSL -o "$VENDOR/xterm/$(basename $f)" "https://unpkg.com/@xterm/xterm@6.0.0/$f"
	done
fi

echo "setup done; next: scripts/build.sh"
