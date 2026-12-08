#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the DKM kernel, the user-space programs and the initramfs.
#
#   build.sh [kernel|user|initramfs|all]      (default: all)
#
# Sources:  $DKM_KSRC  kernel tree with the DKM patch applied
# Outputs:  $DKM_BUILD/bzImage, $DKM_BUILD/initramfs.cpio.gz
#           and copies in v2/web/images/ for the browser demo.
set -e

V2=$(cd "$(dirname "$0")/.." && pwd)
KSRC=${DKM_KSRC:-/home/agent/src/linux}
OUT=${DKM_BUILD:-/home/agent/build}
TOOLS=${DKM_TOOLS:-/home/agent/tools}
KOBJ=$OUT/linux-dkm
CC_USER=${DKM_CC:-$TOOLS/bin/i686-musl-gcc}
STRIP=i686-linux-gnu-strip
JOBS=$(nproc)

export ARCH=i386 CROSS_COMPILE=i686-linux-gnu-

build_kernel() {
	mkdir -p "$KOBJ"
	if [ ! -f "$KOBJ/.config" ] || [ "$V2/kernel/dkm_tiny.config" -nt "$KOBJ/.config" ]; then
		make -s -C "$KSRC" O="$KOBJ" tinyconfig
		cat "$V2/kernel/dkm_tiny.config" >> "$KOBJ/.config"
		make -s -C "$KSRC" O="$KOBJ" olddefconfig 2>&1 | grep -v "reassigning to symbol" || true
		for sym in $(sed -n 's/^\(CONFIG_[A-Z0-9_]*\)=y$/\1/p' "$V2/kernel/dkm_tiny.config"); do
			grep -q "^$sym=y" "$KOBJ/.config" || echo "warning: $sym was not accepted" >&2
		done
	fi
	make -s -C "$KSRC" O="$KOBJ" -j"$JOBS" bzImage
	cp "$KOBJ/arch/x86/boot/bzImage" "$OUT/bzImage"
}

build_user() {
	mkdir -p "$OUT/user"
	make -s -C "$V2" CC="$CC_USER" STRIP="$STRIP" OUT="$OUT/user" -j"$JOBS"
}

build_initramfs() {
	GEN=$KOBJ/usr/gen_init_cpio
	[ -x "$GEN" ] || GEN=$KOBJ/scripts/gen_init_cpio
	LIST=$OUT/initramfs.list
	{
		cat "$V2/rootfs/base.list"
		echo "file /init $V2/rootfs/init 0755 0 0"
		echo "file /bin/busybox $TOOLS/busybox-i686 0755 0 0"
		for a in $(cat "$V2/rootfs/applets"); do
			echo "slink /bin/$a busybox 0777 0 0"
		done
		for f in "$OUT"/user/*; do
			[ -f "$f" ] && echo "file /bin/$(basename "$f") $f 0755 0 0"
		done
		for f in "$V2"/rootfs/etc/dkm/*; do
			[ -f "$f" ] && echo "file /etc/dkm/$(basename "$f") $f 0644 0 0"
		done
	} > "$LIST"
	"$GEN" "$LIST" | gzip -9 > "$OUT/initramfs.cpio.gz"
}

publish() {
	mkdir -p "$V2/web/images"
	cp "$OUT/bzImage" "$OUT/initramfs.cpio.gz" "$V2/web/images/"
	ls -l "$OUT/bzImage" "$OUT/initramfs.cpio.gz"
}

case "${1:-all}" in
kernel)    build_kernel ;;
user)      build_user ;;
initramfs) build_user; build_initramfs ;;
all)       build_kernel; build_user; build_initramfs; publish ;;
*)         echo "usage: $0 [kernel|user|initramfs|all]" >&2; exit 2 ;;
esac
