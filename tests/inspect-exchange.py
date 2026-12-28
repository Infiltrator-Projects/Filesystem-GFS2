# SPDX-License-Identifier: GPL-3.0-or-later
"""Print structural fields from the short-lived Linux fixtures on failure."""
import sys
from struct import unpack_from

with open(sys.argv[1], "rb") as img:
    for index in range(0, 32768, 256):
        data = img.read(4096 * 256)
        if not data:
            break
        for off in range(0, len(data), 4096):
            p = data[off:off+4096]
            if p[:4] != bytes.fromhex("01161970"):
                continue
            kind, = unpack_from(">I", p, 4)
            b = index + off//4096
            if kind == 2:
                print("RG", b, unpack_from(">III4xQQIII", p, 24))
            if kind == 4:
                print("INODE", b, unpack_from(">QQIIIIQQ", p, 24),
                      "flags,format,height", unpack_from(">II2xH", p, 128),
                      "xattr", unpack_from(">Q", p, 160)[0])
                size, = unpack_from(">Q", p, 56)
                if size in (8, 16, 24, 176):
                    print("Counters", p[232:232+min(24, size)].hex())
