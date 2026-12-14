#!/usr/bin/env python
"""build_cpbl_bundle.py - pack the gmbxwc_dll.c inventory into one bundle file.

Usage:
    python build_cpbl_bundle.py [output]

Default output is gmbxwc.dat, the fixed name gmbxwc_ext.dll
auto-loads (DLL directory first, then current directory).

The codepage inventory (codepage, blob file, display name) is read from
g_tables[] in gmbxwc_dll.c and stored in the bundle directory, so
gmbxwc_ext.dll needs no compiled-in table. NORM.DAT, when present, is
appended as the single kind=1 record (Unicode normalization data; loaded on
first use of CodePage_CreateNormalizer). Layout (all little-endian):

    magic 4s 'CPBX', version u32 (=2), count u32,
    count x (kind u32, code_page u32, blob_offset u32, blob_size u32,
             blob_name char[32], display_name char[64]),
    blobs back to back (each either a raw blob or a 'CPLZ' packed container).

kind 0 = codepage table (these come first and form the dense index),
kind 1 = normalization data (code_page is 0). Version 1 bundles (12+32+64
byte records, all codepages) are still read by gmbxwc_ext.dll.

Stock Python 3 only (struct, re).
"""

import os
import re
import struct
import sys

import lz0_enc

SRC = "gmbxwc_dll.c"
DEFAULT_OUT = "gmbxwc.dat"
NORM_FILE = "NORM.DAT"
MAGIC = b"CPBX"
VERSION = 2
KIND_CP = 0
KIND_NORM = 1
NAME_LEN = 32
DISP_LEN = 64
REC_LEN = 16 + NAME_LEN + DISP_LEN


def fail(msg):
    print("build_cpbl_bundle: error: " + msg, file=sys.stderr)
    sys.exit(1)


def main():
    out_path = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_OUT
    if len(sys.argv) > 2:
        print(__doc__)
        sys.exit(1)

    with open(SRC, "r", encoding="utf-8") as f:
        src = f.read()
    m = re.search(r"static const TableEntry g_tables\[\] = \{(.*?)\};", src, re.S)
    if not m:
        fail("%s: g_tables[] block not found" % SRC)
    entries = re.findall(r"\{\s*(\d+)\s*,\s*\"([^\"]*)\"\s*,\s*\"([^\"]*)\"\s*\}",
                         m.group(1))
    if not entries:
        fail("%s: no table entries parsed" % SRC)

    records = []
    for cp_s, blob_name, disp in entries:
        if not os.path.isfile(blob_name):
            fail("blob not found (run from the table directory): %s" % blob_name)
        with open(blob_name, "rb") as f:
            data = f.read()
        if len(data) < 16:
            fail("%s: smaller than a packed/raw blob header" % blob_name)
        raw = lz0_enc.unpack_blob(data) if lz0_enc.is_packed(data) else data
        if len(raw) < 40:
            fail("%s: decoded blob smaller than CodePageHeader" % blob_name)
        magic, header_cp = struct.unpack("<4sI", raw[:8])
        if magic not in (b"CPBL", b"CPB2", b"GB18", b"C219"):
            fail("%s: bad magic %r" % (blob_name, magic))
        if len(raw) < (48 if magic == b"CPB2" else 40):
            fail("%s: smaller than its header" % blob_name)
        if header_cp != int(cp_s):
            fail("%s: header code_page=%d disagrees with inventory %s"
                 % (blob_name, header_cp, cp_s))
        try:
            name_enc = blob_name.encode("ascii")
        except UnicodeEncodeError:
            fail("%s: blob name must be ASCII" % blob_name)
        if len(name_enc) > NAME_LEN - 1:
            fail("%s: blob name too long for directory" % blob_name)
        disp_enc = disp.encode("utf-8")
        if len(disp_enc) > DISP_LEN - 1:
            fail("%s: display name too long for directory" % blob_name)
        records.append((KIND_CP, int(cp_s), name_enc, disp_enc, data))

    if os.path.isfile(NORM_FILE):
        with open(NORM_FILE, "rb") as f:
            data = f.read()
        raw = lz0_enc.unpack_blob(data) if lz0_enc.is_packed(data) else data
        if len(raw) < 56 or raw[:4] != b"NORM":
            fail("%s: not a NORM blob" % NORM_FILE)
        records.append((KIND_NORM, 0, b"NORM.DAT",
                        b"Unicode normalization (Unicode 18.0.0)", data))

    hdr_len = 12
    off = hdr_len + len(records) * REC_LEN
    blob = bytearray()
    blob.extend(struct.pack("<4sII", MAGIC, VERSION, len(records)))
    for kind, cp, name_enc, disp_enc, data in records:
        blob.extend(struct.pack("<IIII", kind, cp, off, len(data)))
        blob.extend(name_enc + b"\0" * (NAME_LEN - len(name_enc)))
        blob.extend(disp_enc + b"\0" * (DISP_LEN - len(disp_enc)))
        off += len(data)
    for _kind, _cp, _name_enc, _disp_enc, data in records:
        blob.extend(data)

    with open(out_path, "wb") as f:
        f.write(blob)
    for i, (kind, cp, name_enc, _disp_enc, data) in enumerate(records):
        print("[%2d] kind=%d cp=%5d %-14s %7d bytes"
              % (i, kind, cp, name_enc.decode("ascii"), len(data)))
    print("wrote %s (%d bytes, %d records)" % (out_path, len(blob), len(records)))


if __name__ == "__main__":
    main()
