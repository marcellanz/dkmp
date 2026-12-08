#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Write the DKM kernel change as a patch against the base commit, plus
# plain copies of the files that are new, into v2/kernel/.
set -e

V2=$(cd "$(dirname "$0")/.." && pwd)
KSRC=${DKM_KSRC:-/home/agent/src/linux}
BASE=${DKM_KBASE:-36727e33dc6a7655d52370afb22696a0b418d70c}

cd "$KSRC"
git add -N include/linux/dkm.h include/uapi/linux/dkm.h kernel/dkm.c
git diff "$BASE" > "$V2/kernel/linux-7.4_dkm.patch"
mkdir -p "$V2/kernel/new-files/include/linux" "$V2/kernel/new-files/include/uapi/linux" \
	 "$V2/kernel/new-files/kernel"
cp include/linux/dkm.h "$V2/kernel/new-files/include/linux/"
cp include/uapi/linux/dkm.h "$V2/kernel/new-files/include/uapi/linux/"
cp kernel/dkm.c "$V2/kernel/new-files/kernel/"
# the user space programs build against this copy
cp include/uapi/linux/dkm.h "$V2/include/linux/dkm.h"
git diff --stat "$BASE" | tail -1
