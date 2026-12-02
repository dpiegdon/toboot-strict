# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
#
# Name and version of this bootloader as users see it: in the USB product
# string ("Tomu Bootloader (N) <TOBOOT_VERSION>") and in the names of the
# release images.  Deliberately independent of git tags, so that every clone
# and every source tarball builds the same, identifiable string.
#
# TOBOOT_BASE is the upstream Toboot release this fork is based on;
# TOBOOT_REVISION counts this fork's releases on top of that base.

TOBOOT_NAME     = toboot-strict
TOBOOT_BASE     = v2.0-rc7
TOBOOT_REVISION = 1
TOBOOT_VERSION  = $(TOBOOT_BASE)+$(TOBOOT_NAME).$(TOBOOT_REVISION)
