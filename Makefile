# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
#
#   make test      host-side unit tests (tests/host): must pass on the current
#                  sources and fail on the earlier dfu.c versions kept there
#   make release   build Toboot and the self-installing (boosted) updater into
#                  release/, verify them (tools/verify_release.py) and run the
#                  host tests, which also download the new updater image
#   make dist      make release, then store the images under
#                  dist/<version>/ (kept in git: the known good binaries of
#                  each version).  Refuses to replace stored images with
#                  different ones unless FORCE=1 is given.
#   make install   install the newest bootloader stored in dist/ on a Tomu
#                  that is in bootloader mode, with dfu-util (its updater;
#                  works from Toboot and from any toboot-strict).  This
#                  erases the installed program and its data; a power loss
#                  while the updater runs needs SWD to repair.
#   make clean     remove all build output (not dist/)
#
# Needs: gcc, make, python3, arm-none-eabi-gcc, dfu-suffix (from dfu-util).

include version.mk

RELEASE := release
NAME    := $(TOBOOT_NAME)
# Keep the build directory out of the debug information, so that the ELF
# files are the same wherever the tree is built (the .bin files are anyway).
REPRO   := ADD_CFLAGS=-ffile-prefix-map=$(CURDIR)/=

DIST    := dist/$(TOBOOT_VERSION)
IMAGES  := $(NAME).bin $(NAME)-boosted.bin $(NAME)-boosted.dfu

.PHONY: all test release dist install clean

all: release

test:
	$(MAKE) -C tests/host test

release:
	$(MAKE) -C src clean
	$(MAKE) -C src $(REPRO)
	$(MAKE) -C updater clean
	$(MAKE) -C updater $(REPRO)
	cc -O2 -Wall -Wextra -o updater/make-booster updater/make-booster.c
	rm -rf $(RELEASE)
	mkdir -p $(RELEASE)
	cp src/toboot.bin  $(RELEASE)/$(NAME).bin
	cp src/toboot.elf  $(RELEASE)/$(NAME).elf
	cp src/toboot.ihex $(RELEASE)/$(NAME).ihex
	cd updater && ./make-booster ../src/toboot.bin ../$(RELEASE)/$(NAME)-boosted.bin
	cp $(RELEASE)/$(NAME)-boosted.bin $(RELEASE)/$(NAME)-boosted.dfu
	dfu-suffix --vid 0x1209 --pid 0x70b1 --add $(RELEASE)/$(NAME)-boosted.dfu
	python3 tools/verify_release.py --name $(NAME) --version '$(TOBOOT_VERSION)' \
		--booster updater/booster.bin --booster-elf updater/booster.elf $(RELEASE)
	$(MAKE) -C tests/host test
	# Only after every check has passed, so a failed run leaves no
	# complete-looking release directory.
	cp -r LICENSE LICENSES.md LICENSES $(RELEASE)/
	cd $(RELEASE) && sha256sum $(NAME).bin $(NAME).elf $(NAME).ihex \
		$(NAME)-boosted.bin $(NAME)-boosted.dfu > SHA256SUMS
	@cat $(RELEASE)/SHA256SUMS

# A different compiler can produce a different, untested bootloader from
# the same sources.  The images stored for a version are the ones that were
# tested; they are only replaced on purpose.
dist: release
	@if [ -e $(DIST)/SHA256SUMS ] && [ "$(FORCE)" != 1 ]; then \
	  for f in $(IMAGES); do \
	    cmp -s $(RELEASE)/$$f $(DIST)/$$f || { \
	      echo "dist: $$f differs from the image stored in $(DIST)."; \
	      echo "dist: keeping the stored one.  Raise TOBOOT_REVISION in"; \
	      echo "dist: version.mk for a new version, or run make dist FORCE=1."; \
	      exit 1; }; \
	  done; \
	  echo "dist: this build reproduces the images stored in $(DIST)."; \
	else \
	  mkdir -p $(DIST) && \
	  for f in $(IMAGES); do cp $(RELEASE)/$$f $(DIST)/ || exit 1; done && \
	  (cd $(DIST) && sha256sum $(IMAGES) > SHA256SUMS) && \
	  { arm-none-eabi-gcc --version | head -n 1; \
	    arm-none-eabi-ld --version | head -n 1; } > $(DIST)/BUILDINFO && \
	  echo "dist: stored in $(DIST):" && cat $(DIST)/SHA256SUMS; \
	fi

# The newest stored version, by version order.
LATEST = $(lastword $(shell ls -d dist/v* 2>/dev/null | sort -V))

install:
	@[ -n "$(LATEST)" ] || { \
	  echo "install: no images stored in dist/ (make dist stores them;"; \
	  echo "install: your own build is release/$(NAME)-boosted.dfu)."; exit 1; }
	@cd $(LATEST) && sha256sum --quiet -c SHA256SUMS
	@echo "install: $(LATEST)."
	@echo "install: this erases the installed program and its data."
	@echo "install: DO NOT UNPLUG the key until its LEDs alternate again."
	dfu-util -d 1209:70b1 -D $(LATEST)/$(NAME)-boosted.dfu

clean:
	$(MAKE) -C src clean
	$(MAKE) -C updater clean
	$(MAKE) -C tests/host clean
	rm -f updater/make-booster
	rm -rf $(RELEASE)
