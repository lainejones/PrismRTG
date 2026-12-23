#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Laine Jones
"""check060.py FILE... - instructions in Amiga executables that a 68060 does not have.

Until 68060.library is loaded from disk nobody emulates them, so code that runs during the
boot must be free of them: MULU.L/MULS.L with a 64 bit product, DIVU.L/DIVS.L with a 64 bit
dividend, MOVEP, CHK2, CMP2, CAS2 (and misaligned CAS, which cannot be seen here).
Needs m68k-amigaos-objdump (run it under WSL). It reads code hunks from start to end, so data
between the code can give a false alarm; what is most likely that (strings, too) is marked (data?). Exit code 1 if it found any.
"""
import os
import re
import struct
import subprocess
import sys
import tempfile

OBJDUMP = "/opt/amiga/bin/m68k-amigaos-objdump"


def code_hunks(d):
    be = lambda o: struct.unpack_from(">I", d, o)[0]
    if be(0) != 0x3F3 or be(4):
        sys.exit("not an Amiga executable")
    p = 20 + 4 * be(8)
    while p < len(d):
        t = be(p) & 0x3FFFFFFF
        p += 4
        if t in (0x3E9, 0x3EA):
            n = be(p) * 4
            if t == 0x3E9:
                yield d[p + 4:p + 4 + n]
            p += 4 + n
        elif t == 0x3EB:
            p += 4
        elif t == 0x3EC:
            while be(p):
                p += 8 + 4 * be(p)
            p += 4
        elif t in (0x3F7, 0x3FC):
            s = p
            while struct.unpack_from(">H", d, p)[0]:
                p += 4 + 2 * struct.unpack_from(">H", d, p)[0]
            p += 2
            p += (s - p) % 4
        elif t == 0x3F0:
            while be(p):
                p += 4 * (be(p) & 0xFFFFFF) + 8
            p += 4
        elif t == 0x3F1:
            p += 4 + 4 * be(p)
        elif t != 0x3F2:
            sys.exit("hunk $%x" % t)


def in_string(code, at):
    """inside a C string of 6 characters or more: "FAILED" reads as a DIVUL.L"""
    text = lambda c: 32 <= c < 127 or c in (9, 10)
    a = b = at
    while a > 0 and text(code[a - 1]):
        a -= 1
    while b < len(code) and text(code[b]):
        b += 1
    return b >= at + 2 and b - a >= 6 and code[b:b + 1] == b"\0" == code[a - 1:a]


def bad(code):
    with tempfile.NamedTemporaryFile(delete=False) as f:
        f.write(code)
    out = subprocess.run([OBJDUMP, "-D", "-b", "binary", "-m", "m68k:68020", f.name],
                         capture_output=True, text=True, check=True).stdout
    os.unlink(f.name)
    n = 0
    for line in out.splitlines():
        m = re.match(r"\s*([0-9a-f]+):\t((?:[0-9a-f]{4} ?)+)\s*\t(.*)", line)
        if not m:
            continue
        n += 1
        w = [int(x, 16) for x in m.group(2).split()]
        op = w[0]
        if (op & 0xFF80 == 0x4C00 and len(w) > 1 and w[1] & 0x0400      # mul/div .l, the 64 bit forms
                or op & 0xF138 == 0x0108                                # movep
                or op & 0xF9C0 == 0x00C0 and op >> 9 & 3 != 3 and op & 0x38 >= 0x10 and len(w) > 1 and not w[1] & 0x07FF
                or op in (0x0CFC, 0x0EFC)):                             # cas2
            at = int(m.group(1), 16)
            yield at, m.group(3), in_string(code, at)
    if n < 10:
        sys.exit("the disassembler gave nothing")


rc = 0
for path in sys.argv[1:] or sys.exit(__doc__):
    k = 0
    for h, code in enumerate(code_hunks(open(path, "rb").read())):
        for at, text, string in bad(code):
            data = string or text.startswith(("movep", "chk2", "cmp2"))     # gcc never writes these: a table or a string
            print("%s: code hunk %d +$%05x  %s%s" % (path, h, at, text, "   (data?)" if data else ""))
            k += not data
    print("%s: %s" % (path, "%d instructions a 68060 lacks" % k if k else "ok"))
    rc |= k > 0
sys.exit(rc)
