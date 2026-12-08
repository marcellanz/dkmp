/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Stand-in for the kernel's <linux/types.h>, so that the copy of
 * include/uapi/linux/dkm.h in this directory can be used unchanged with a
 * C library that ships no kernel headers.
 */
#ifndef DKM_LINUX_TYPES_SHIM_H
#define DKM_LINUX_TYPES_SHIM_H

#include <stdint.h>

typedef int32_t  __s32;
typedef uint32_t __u32;
typedef uint64_t __u64;
typedef uint64_t __attribute__((aligned(8))) __aligned_u64;

#endif
