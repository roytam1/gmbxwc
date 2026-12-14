#!/usr/bin/env python3
"""build_cpbl_norm.py - build NORM.DAT, the Unicode normalization data blob.

Usage:
    python build_cpbl_norm.py [UnicodeData.txt] [CompositionExclusions.txt] [NORM.DAT]

Defaults are the vendored files under unicode/. The output is packed with the
same 'CPLZ' container as the codepage tables (lz0_enc.py).

Blob layout (little-endian, all sections 4-byte aligned):

    'NORM' | u32 version | u32 unicode_version | u32 flags
    | u32 off_canon | u32 canon_count
    | u32 off_compat | u32 compat_count
    | u32 off_pool | u32 pool_count       (u32 codepoints)
    | u32 off_ccc | u32 ccc_count         ({ u32 cp; u8 ccc; u8 pad[3] })
    | u32 off_comp | u32 comp_count       ({ u32 starter; u32 combining; u32 composed })

    canon/compat entry: { u32 cp; u16 pool_offset; u8 len; u8 kind }   (8 bytes)
    kind 0 = canonical, 1 = compatibility-only (NFKD; also used for the few
    canonical characters whose compatibility expansion differs).

`canon` and `compat` tables are sorted by codepoint. `pool` stores fully
expanded sequences. Hangul syllables are algorithmic and are not stored.

The source data is Unicode 18.0.0; see unicode/README.md.
"""

import os
import struct
import sys

import lz0_enc

MAGIC = b"NORM"
FORMAT_VERSION = 1
UNICODE_VERSION = 0x00120000  # 18.0.0 -> major<<16 | minor<<8 | patch
FLAG_CANON = 1
FLAG_COMPAT = 2

HDR_SIZE = 56


def fail(msg):
    print("build_cpbl_norm: error: " + msg, file=sys.stderr)
    sys.exit(1)


def parse_unicode_data(path):
    raw = {}   # cp -> (is_compat, [cp...]) one-step mapping
    ccc = {}   # cp -> nonzero combining class
    with open(path, "r", encoding="utf-8") as f:
        for line in f:
            fields = line.rstrip("\n").split(";")
            if len(fields) < 6:
                continue
            try:
                cp = int(fields[0], 16)
                combining = int(fields[3])
            except ValueError:
                continue
            if combining:
                ccc[cp] = combining
            field = fields[5].strip()
            if field:
                parts = field.split()
                is_compat = parts[0].startswith("<")
                if is_compat:
                    parts = parts[1:]
                raw[cp] = (is_compat, [int(x, 16) for x in parts])
    return raw, ccc


def parse_exclusions(path):
    result = set()
    with open(path, "r", encoding="utf-8") as f:
        for line in f:
            line = line.split("#", 1)[0]
            for token in line.split():
                try:
                    result.add(int(token, 16))
                except ValueError:
                    pass
    return result


def make_expander(raw):
    canon_cache = {}
    compat_cache = {}

    def expand(cp, compat):
        cache = compat_cache if compat else canon_cache
        if cp in cache:
            return cache[cp]
        if 0xAC00 <= cp <= 0xD7A3:  # Hangul syllable: algorithmic
            s = cp - 0xAC00
            seq = [0x1100 + s // 588, 0x1161 + (s % 588) // 28]
            if s % 28:
                seq.append(0x11A7 + s % 28)
        elif cp in raw and (compat or not raw[cp][0]):
            seq = []
            for part in raw[cp][1]:
                seq.extend(expand(part, compat))
        else:
            seq = [cp]
        cache[cp] = seq
        return seq

    return expand


def main():
    ud_path = sys.argv[1] if len(sys.argv) > 1 else os.path.join("unicode", "UnicodeData.txt")
    ce_path = sys.argv[2] if len(sys.argv) > 2 else os.path.join("unicode", "CompositionExclusions.txt")
    out_path = sys.argv[3] if len(sys.argv) > 3 else "NORM.DAT"

    raw, ccc = parse_unicode_data(ud_path)
    if not raw:
        fail("no decompositions parsed from %s" % ud_path)
    expand = make_expander(raw)

    canon = []   # (cp, offset, len)
    compat = []  # (cp, offset, len) only when different from canon
    pool = []

    def add_pool(seq):
        off = len(pool)
        pool.extend(seq)
        return off

    for cp in range(0x110000):
        if cp not in raw:
            continue
        c = expand(cp, False)
        k = expand(cp, True)
        if c != [cp]:
            canon.append((cp, add_pool(c), len(c)))
        if k != [cp] and k != c:
            compat.append((cp, add_pool(k), len(k)))

    if len(pool) > 0xFFFF:
        fail("decomposition pool has %d codepoints; u16 offsets are too small" % len(pool))

    # Composition pairs from one-step canonical decompositions.
    exclusions = parse_exclusions(ce_path)
    pairs = set()
    for cp, (is_compat, seq) in raw.items():
        if is_compat or len(seq) != 2 or cp in exclusions:
            continue
        first, second = seq
        if ccc.get(first, 0) != 0:  # non-starter decomposition
            continue
        pairs.add((first, second, cp))
    pairs = sorted(pairs)

    ccc_list = sorted(ccc.items())

    # Header + sections
    off_canon = HDR_SIZE
    off_compat = off_canon + len(canon) * 8
    off_pool = off_compat + len(compat) * 8
    off_ccc = off_pool + len(pool) * 4
    off_comp = off_ccc + len(ccc_list) * 8
    total = off_comp + len(pairs) * 12

    blob = bytearray()
    blob.extend(struct.pack(
        "<4s13I", MAGIC, FORMAT_VERSION, UNICODE_VERSION, FLAG_CANON | FLAG_COMPAT,
        off_canon, len(canon),
        off_compat, len(compat),
        off_pool, len(pool),
        off_ccc, len(ccc_list),
        off_comp, len(pairs)))

    for cp, off, length in canon:
        blob.extend(struct.pack("<IHBB", cp, off, length, 0))
    for cp, off, length in compat:
        blob.extend(struct.pack("<IHBB", cp, off, length, 1))
    for cp in pool:
        blob.extend(struct.pack("<I", cp))
    for cp, combining in ccc_list:
        blob.extend(struct.pack("<IB3x", cp, combining))
    for starter, combining, composed in pairs:
        blob.extend(struct.pack("<III", starter, combining, composed))

    if len(blob) != total:
        fail("internal size mismatch (%d != %d)" % (len(blob), total))

    packed, info = lz0_enc.pack_blob(bytes(blob))
    with open(out_path, "wb") as f:
        f.write(packed)

    print("Unicode %d.%d.%d: %d canon, %d compat-only, %d pool, %d ccc, %d pairs"
          % (UNICODE_VERSION >> 16, (UNICODE_VERSION >> 8) & 0xFF, UNICODE_VERSION & 0xFF,
             len(canon), len(compat), len(pool), len(ccc_list), len(pairs)))
    print("wrote %s: %d -> %d bytes (%.1f%%, stride %d)"
          % (out_path, len(blob), len(packed), 100.0 * len(packed) / len(blob), info["stride"]))


if __name__ == "__main__":
    main()
