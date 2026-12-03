# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
#
# Name and version of this bootloader as users see it: in the USB product
# string ("<TOBOOT_NAME> (N) <TOBOOT_VERSION>"), in the release tag and in
# the name of the directory under dist/.  Deliberately independent of git,
# so that every clone and every source tarball builds the same string.
#
# The numbering is this fork's own.  It starts at v3.0 to stay clear of
# Toboot's v2.0 release candidates, from which the fork was taken
# (v2.0-rc7).  An earlier, unreleased version of the fork showed
# "Tomu Bootloader (N) v2.0-rc7+toboot-strict.1".

TOBOOT_NAME    = toboot-strict
TOBOOT_VERSION = v3.0
# The same as bcdDevice of the USB device descriptor (0xMMmm: 3.00).
TOBOOT_BCD     = 0x0300
