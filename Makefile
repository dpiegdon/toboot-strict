# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
#
#   make test      host-side unit tests (tests/host): must pass on the current
#                  sources and fail on the earlier dfu.c versions kept there
#   make release   build Toboot and the self-installing (boosted) updater into
#                  release/, verify them (tests/verify_release.py) and run the
#                  host tests, which also download the new updater image
#   make clean     remove all build output
#
# Needs: gcc, make, python3, arm-none-eabi-gcc, dfu-suffix (from dfu-util).

include version.mk

RELEASE := release
NAME    := $(TOBOOT_NAME)
# Keep the build directory out of the debug information, so that the ELF
# files are the same wherever the tree is built (the .bin files are anyway).
REPRO   := ADD_CFLAGS=-ffile-prefix-map=$(CURDIR)/=

.PHONY: all test release clean

all: release

test:
	$(MAKE) -C tests/host test

release:
	$(MAKE) -C toboot clean
	$(MAKE) -C toboot $(REPRO)
	$(MAKE) -C booster clean
	$(MAKE) -C booster $(REPRO)
	cc -O2 -Wall -Wextra -o booster/make-booster booster/make-booster.c
	rm -rf $(RELEASE)
	mkdir -p $(RELEASE)
	cp toboot/toboot.bin  $(RELEASE)/$(NAME).bin
	cp toboot/toboot.elf  $(RELEASE)/$(NAME).elf
	cp toboot/toboot.ihex $(RELEASE)/$(NAME).ihex
	cd booster && ./make-booster ../toboot/toboot.bin ../$(RELEASE)/$(NAME)-boosted.bin
	cp $(RELEASE)/$(NAME)-boosted.bin $(RELEASE)/$(NAME)-boosted.dfu
	dfu-suffix --vid 0x1209 --pid 0x70b1 --add $(RELEASE)/$(NAME)-boosted.dfu
	python3 tests/verify_release.py --name $(NAME) --version '$(TOBOOT_VERSION)' \
		--booster booster/booster.bin --booster-elf booster/booster.elf $(RELEASE)
	$(MAKE) -C tests/host test
	# Only after every check has passed, so a failed run leaves no
	# complete-looking release directory.
	cp -r LICENSE LICENSES.md LICENSES $(RELEASE)/
	cd $(RELEASE) && sha256sum $(NAME).bin $(NAME).elf $(NAME).ihex \
		$(NAME)-boosted.bin $(NAME)-boosted.dfu > SHA256SUMS
	@cat $(RELEASE)/SHA256SUMS

clean:
	$(MAKE) -C toboot clean
	$(MAKE) -C booster clean
	$(MAKE) -C tests/host clean
	rm -f booster/make-booster
	rm -rf $(RELEASE)
