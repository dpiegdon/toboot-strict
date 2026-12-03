# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
#
# Host-side unit tests for toboot/dfu.c and toboot/toboot.c.
#
#   make test     build and run the tests against the sources in ../../toboot
#                 (all must pass), then against the earlier versions in
#                 variants/ (upstream Toboot, toboot-strict.1), where tests
#                 must fail.  No git needed.
#
# The device sources are compiled unmodified.  They are copied into the build
# directory first so that their #include "mcu.h" (and, for the variants,
# "toboot-internal.h") picks up the right file: a quoted #include always
# searches the including file's own directory first.

TOBOOT    := ../../toboot
CC        ?= gcc
SAN       := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
CFLAGS    := -std=gnu11 -g -O1 -Wall -Wextra $(SAN) -Ishim -I$(TOBOOT)
# Device code casts addresses to uint32_t; harmless here, see TB_FLASH_ADDR.
DEVFLAGS  := -Wno-pointer-to-int-cast -Wno-int-to-pointer-cast -Wno-unused-parameter \
             -include shim/tb_flash.h
# Linker symbols the device code uses, as in the device link of each version.
LDSYMS_COMMON := -no-pie \
             -Wl,--defsym,__ram_start__=0x20000008 \
             -Wl,--defsym,__ram_end__=0x20002000 \
             -Wl,--defsym,__app_end__=0x10000
LDSYMS_CURRENT := $(LDSYMS_COMMON) -Wl,--defsym,__app_start__=0x2000
# toboot-strict.1 and upstream: tb_first_free_address() = 0x1800 (page 6)
LDSYMS_OLD := $(LDSYMS_COMMON) -Wl,--defsym,__app_start__=0x4000 \
             -Wl,--defsym,_eflash=0x440 \
             -Wl,--defsym,_sdtext=0x20000008 \
             -Wl,--defsym,_edtext=0x200012d4
# The updater built by `make release` is downloaded in the tests too, and so
# is upstream Toboot's prebuilt updater (the way back to upstream) if a clone
# of upstream lies next to this repository; neither is part of the sources.
BOOSTED          ?= $(firstword $(wildcard ../../release/*-boosted.bin))
UPSTREAM_BOOSTED ?= $(firstword $(wildcard ../../../upstream/toboot/prebuilt/toboot-boosted.bin))
RUNENV    := TOBOOT_BOOSTED=$(BOOSTED) TOBOOT_UPSTREAM_BOOSTED=$(UPSTREAM_BOOSTED)

.PHONY: all test test-current test-variants clean

all: build/test_dfu

test: test-current test-variants

test-current: build/test_dfu
	$(RUNENV) ./build/test_dfu

# Each earlier version must fail; only the results and the summary of each
# run are shown (full output in build-*/log.txt).
test-variants: build-upstream/test_dfu build-v1/test_dfu
	@for v in upstream v1; do \
		echo "== tests against variants/$$v (failures expected)"; \
		if $(RUNENV) ./build-$$v/test_dfu > build-$$v/log.txt 2>&1; then \
			echo "UNEXPECTED: all tests passed against variants/$$v"; exit 1; \
		fi; \
		grep -E '^(ok|FAIL|info|skip)|tests,' build-$$v/log.txt; \
	done

# build_rules(dir, dfu.c, toboot.c, toboot-internal.h, app magic, extra CFLAGS for dfu.c, ldsyms)
define build_rules
$(1)/dfu.c: $(2) | $(1)
	cp $$< $$@
$(1)/toboot.c: $(3) | $(1)
	cp $$< $$@
$(1)/toboot-internal.h: $(4) | $(1)
	cp $$< $$@
$(1)/dfu.o: $(1)/dfu.c $(1)/toboot-internal.h shim/mcu.h shim/tb_flash.h
	$$(CC) $$(CFLAGS) $$(DEVFLAGS) $(6) -Dmemcpy=dfu_memcpy -c $$< -o $$@
$(1)/toboot.o: $(1)/toboot.c $(1)/toboot-internal.h shim/tb_flash.h
	$$(CC) $$(CFLAGS) $$(DEVFLAGS) -c $$< -o $$@
$(1)/sim.o: sim.c sim.h shim/mcu.h | $(1)
	$$(CC) $$(CFLAGS) -DAPP_MAGIC=$(5) -c $$< -o $$@
$(1)/test_dfu.o: test_dfu.c sim.h | $(1)
	$$(CC) $$(CFLAGS) -DAPP_MAGIC=$(5) -c $$< -o $$@
$(1)/test_dfu: $(1)/dfu.o $(1)/toboot.o $(1)/sim.o $(1)/test_dfu.o
	$$(CC) $$(CFLAGS) $$^ $(7) -o $$@
$(1):
	mkdir -p $$@
endef

$(eval $(call build_rules,build,$(TOBOOT)/dfu.c,$(TOBOOT)/toboot.c,$(TOBOOT)/toboot-internal.h,0x57c7b002u,,$(LDSYMS_CURRENT)))
# Upstream's dfu.c runs with toboot-strict.1's toboot.c, which has the same
# interface plus the TB_FLASH_ADDR hook these tests need (upstream reads
# flash at absolute addresses).  Upstream evaluates 1 << 31 for mask bits 31
# and 63; that is undefined behaviour in C (harmless with GCC on ARM) and not
# what these tests are about, so it is not trapped there.
$(eval $(call build_rules,build-upstream,variants/upstream/dfu.c,variants/v1/toboot.c,variants/v1/toboot-internal.h,0x907070b2u,-fno-sanitize=shift,$(LDSYMS_OLD)))
$(eval $(call build_rules,build-v1,variants/v1/dfu.c,variants/v1/toboot.c,variants/v1/toboot-internal.h,0x907070b2u,,$(LDSYMS_OLD)))

clean:
	rm -rf build build-upstream build-v1 build-previous
