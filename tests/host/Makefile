# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
#
# Host-side unit tests for toboot/dfu.c and toboot/toboot.c.
#
#   make test     build and run the tests against the sources in ../../toboot
#                 (all must pass), then against the two earlier versions of
#                 dfu.c in variants/ (upstream, and the first toboot-strict
#                 fix), where tests must fail.  No git needed.
#
# The device sources are compiled unmodified.  They are copied into the build
# directory first so that their #include "mcu.h" picks up shim/mcu.h (the
# simulated flash controller) instead of the real register definitions:
# a quoted #include always searches the including file's own directory first.

TOBOOT    := ../../toboot
CC        ?= gcc
SAN       := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
CFLAGS    := -std=gnu11 -g -O1 -Wall -Wextra $(SAN) -Ishim -I$(TOBOOT)
# Device code casts addresses to uint32_t; harmless here, see TB_FLASH_ADDR.
DEVFLAGS  := -Wno-pointer-to-int-cast -Wno-int-to-pointer-cast -Wno-unused-parameter
# Linker symbols toboot.c and dfu.c use, set as in the device link of this
# version (tb_first_free_address() = 0x1800, page 6 = FIRST_FREE_PAGE in sim.h).
LDSYMS    := -no-pie \
             -Wl,--defsym,_eflash=0x440 \
             -Wl,--defsym,_sdtext=0x20000008 \
             -Wl,--defsym,_edtext=0x200012d4 \
             -Wl,--defsym,__app_start__=0x4000 \
             -Wl,--defsym,__app_end__=0x10000
# A freshly built updater image (make release) is downloaded in the tests too.
BOOSTED   ?= $(firstword $(wildcard ../../release/*-boosted.bin))

.PHONY: all test test-current test-variants clean

all: build/test_dfu

test: test-current test-variants

test-current: build/test_dfu
	TOBOOT_BOOSTED_BIN=$(BOOSTED) ./build/test_dfu

# Each earlier version must fail; only the failing tests and the summary of
# each run are shown (full output in build-*/log.txt).
test-variants: build-upstream/test_dfu build-previous/test_dfu
	@for v in upstream previous; do \
		echo "== tests against variants/$$v/dfu.c (failures expected)"; \
		if TOBOOT_BOOSTED_BIN=$(BOOSTED) ./build-$$v/test_dfu > build-$$v/log.txt 2>&1; then \
			echo "UNEXPECTED: all tests passed against variants/$$v/dfu.c"; exit 1; \
		fi; \
		grep -E '^(ok|FAIL)|tests,' build-$$v/log.txt; \
	done

define build_rules
$(1)/dfu.c: $(2) | $(1)
	cp $$< $$@
$(1)/dfu.o: CFLAGS += $(3)
$(1)/toboot.c: $(TOBOOT)/toboot.c | $(1)
	cp $$< $$@
$(1)/dfu.o: $(1)/dfu.c shim/mcu.h
	$$(CC) $$(CFLAGS) $$(DEVFLAGS) -Dmemcpy=dfu_memcpy -c $$< -o $$@
$(1)/toboot.o: $(1)/toboot.c shim/tb_flash.h
	$$(CC) $$(CFLAGS) $$(DEVFLAGS) -include shim/tb_flash.h -c $$< -o $$@
$(1)/sim.o: sim.c sim.h shim/mcu.h | $(1)
	$$(CC) $$(CFLAGS) -c $$< -o $$@
$(1)/test_dfu.o: test_dfu.c sim.h | $(1)
	$$(CC) $$(CFLAGS) -c $$< -o $$@
$(1)/extra.o: $(4) sim.h | $(1)
	$$(CC) $$(CFLAGS) -I. -c $$< -o $$@
$(1)/test_dfu: $(1)/dfu.o $(1)/toboot.o $(1)/sim.o $(1)/test_dfu.o $(1)/extra.o
	$$(CC) $$(CFLAGS) $$^ $$(LDSYMS) -o $$@
$(1):
	mkdir -p $$@
endef

$(eval $(call build_rules,build,$(TOBOOT)/dfu.c,,shim/empty.c))
# Upstream's dfu.c evaluates 1 << 31 for mask bits 31 and 63; that is undefined
# behaviour in C (harmless with GCC on ARM) and is not what these tests are
# about, so it is not trapped there.
$(eval $(call build_rules,build-upstream,variants/upstream/dfu.c,-fno-sanitize=shift,shim/empty.c))
$(eval $(call build_rules,build-previous,variants/previous/dfu.c,-include variants/previous/compat.h,variants/previous/compat.c))

clean:
	rm -rf build build-upstream build-previous build-unfixed
