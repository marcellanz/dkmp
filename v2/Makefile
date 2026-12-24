# SPDX-License-Identifier: GPL-2.0-or-later
# User-space part of DKM: csd, ikcd, csm and the demo programs.
# Built as static i386 binaries (see scripts/build.sh).

CC      ?= cc
STRIP   ?= strip
OUT     ?= build
CFLAGS  ?= -Os -Wall -Wextra -Wno-unused-parameter
CFLAGS  += -static -Iinclude
LDLIBS  += -lpthread

CSD_SRC  := $(wildcard csd/*.c)
IKCD_SRC := $(wildcard ikcd/*.c) csd/csp.c
CSM_SRC  := $(wildcard csm/*.c) csd/csp.c
DEMO_SRC := $(wildcard demo/*.c)

PROGS := $(if $(CSD_SRC),$(OUT)/csd) $(if $(IKCD_SRC),$(OUT)/ikcd) \
	 $(if $(wildcard csm/*.c),$(OUT)/csm) \
	 $(patsubst demo/%.c,$(OUT)/%,$(DEMO_SRC))

all: $(PROGS)

$(OUT)/csd: $(CSD_SRC) $(wildcard csd/*.h include/*.h)
	$(CC) $(CFLAGS) -o $@ $(CSD_SRC) $(LDLIBS) -lm
	$(STRIP) $@

$(OUT)/ikcd: $(IKCD_SRC) $(wildcard ikcd/*.h include/*.h) csd/csda.h csd/csp.h
	$(CC) $(CFLAGS) -o $@ $(IKCD_SRC) $(LDLIBS)
	$(STRIP) $@

$(OUT)/csm: $(CSM_SRC) $(wildcard include/*.h)
	$(CC) $(CFLAGS) -o $@ $(CSM_SRC)
	$(STRIP) $@

$(OUT)/%: demo/%.c $(wildcard include/*.h)
	$(CC) $(CFLAGS) -o $@ $< $(LDLIBS) -lm
	$(STRIP) $@

clean:
	rm -f $(PROGS)

.PHONY: all clean
