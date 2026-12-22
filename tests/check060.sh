#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Laine Jones
# PrismD and the board drivers may run before 68060.library is loaded (from a
# Kickstart): no instruction a 68060 only has in software. gcc makes a 64-bit
# MULU.L of a division by a constant; src/div.h has the ways around it.
# Run inside WSL from the repository root, after a build: sh tests/check060.sh
set -eu
OUT=${OUT:-out}
if [ ! -f "$OUT/PrismD" ]; then echo "check060: no $OUT/PrismD, build first" >&2; exit 1; fi
if ! python3 tests/check060.py "$OUT/PrismD" "$OUT"/Drivers/*.driver >"$OUT/check060.txt"; then
    grep -v "(data?)" "$OUT/check060.txt"
    echo "check060 FAILED: instructions a 68060 lacks" >&2
    exit 1
fi
echo "check060 passed"
