#!/usr/bin/env python3
"""Addend fixups for BlocksDS .dsl overlays (MFX1 format).

The libnds DSL loader writes the plain symbol value S for an R_ARM_ABS32 / R_ARM_TARGET1
relocation against a main-binary symbol and drops the in-place addend A.
This tool writes a sidecar .fix file applied right after dlopen():

  "MFX1", u32 anchor (st_value of mml2_ovl_desc), u32 count, count x (u32 offset, s32 addend)
"""
import struct
import sys

R_ARM_ABS32 = 2
R_ARM_TARGET1 = 38


def parse(path):
    d = open(path, "rb").read()
    if d[:4] != b"\x7fELF":
        raise SystemExit(path + ": not an ELF")
    shoff, = struct.unpack_from("<I", d, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", d, 0x2E)
    secs = [struct.unpack_from("<10I", d, shoff + i * shentsize) for i in range(shnum)]

    def sstr(tab, off):
        o = secs[tab][4] + off
        return d[o : d.index(b"\0", o)].decode()

    symtab = next(i for i, s in enumerate(secs) if s[1] == 2)
    strtab = secs[symtab][6]
    so, ss = secs[symtab][4], secs[symtab][5]
    syms = []
    for k in range(ss // 16):
        nm, val, size, info, other, shndx = struct.unpack_from("<IIIBBH", d, so + 16 * k)
        syms.append((sstr(strtab, nm), val, shndx))
    return d, secs, syms


def fixups(path):
    d, secs, syms = parse(path)
    out = []
    anchor = None
    for nm, val, shndx in syms:
        if nm == "mml2_ovl_desc":
            anchor = val
    for s in secs:
        if s[1] != 9:  # SHT_REL
            continue
        target = secs[s[7]]
        for k in range(s[5] // 8):
            off, info = struct.unpack_from("<II", d, s[4] + 8 * k)
            typ, si = info & 0xFF, info >> 8
            if typ not in (R_ARM_ABS32, R_ARM_TARGET1):
                continue
            nm, val, shndx = syms[si]
            if shndx != 0:
                continue
            a, = struct.unpack_from("<i", d, target[4] + off)
            if a != 0:
                out.append((target[3] + off, a, nm))
    return anchor, out


def main(argv):
    anchor, fx = fixups(argv[0])
    if anchor is None:
        raise SystemExit(argv[0] + ": missing mml2_ovl_desc")
    with open(argv[1], "wb") as f:
        f.write(b"MFX1" + struct.pack("<II", anchor, len(fx)))
        for off, a, _ in fx:
            f.write(struct.pack("<Ii", off, a))


if __name__ == "__main__":
    main(sys.argv[1:])
