#!/usr/bin/env python3
"""lz0_enc.py - the packed CPBL container, built on upstream's LZ0 Python codec.

The LZ0 v0.1 encoder and decoder are upstream's zero-dependency reference
module, vendored verbatim as third_party/lz0/lz0_ref.py. This file only adds
what gmbxwc needs:

  * the 'CPLZ' container (little-endian):
        'CPLZ' | u32 raw_size | u32 payload_size | u32 stride | LZ0 payload
  * the byte-plane shuffle that makes the tables compress much better
  * a best-of-strides packer with a decode self-check

The payload decodes to the blob with its bytes de-interleaved by `stride`
(stride 1 = stored as-is); gmbxwc.c re-interleaves after decoding.
De-interleaving groups the high-byte and low-byte halves of the mostly-16-bit
tables, which compresses much better than the raw byte stream.

Usage:
    python lz0_enc.py pack <input> <output> [--stride N] [--level 1..9] [--raw]
    python lz0_enc.py unpack <input> <output>
    python lz0_enc.py info <input>
"""

import importlib.util
import os
import struct
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
_REF_PATH = os.path.join(_HERE, "third_party", "lz0", "lz0_ref.py")
_spec = importlib.util.spec_from_file_location("lz0_ref", _REF_PATH)
if _spec is None or _spec.loader is None:
    raise ImportError("vendored LZ0 codec not found: %s" % _REF_PATH)
lz0_ref = importlib.util.module_from_spec(_spec)
sys.modules["lz0_ref"] = lz0_ref  # dataclasses resolve annotations through sys.modules
_spec.loader.exec_module(lz0_ref)

Lz0Error = lz0_ref.Lz0Error

MAGIC = b"CPLZ"
HEADER_SIZE = 16
DEFAULT_STRIDES = (1, 2, 4)
DEFAULT_LEVEL = 6


# --------------------------------------------------------------------------
# Upstream codec, wrapped with the defaults this repo uses
# --------------------------------------------------------------------------
def encode_raw(data, level=DEFAULT_LEVEL):
    """Encode `data` as a raw LZ0 v0.1 stream."""
    return lz0_ref.encode_raw(data, level=level)


def decode_raw(data, out_max=None):
    """Decode a raw LZ0 v0.1 stream."""
    return lz0_ref.decode_raw(data, out_max=out_max)


# --------------------------------------------------------------------------
# Byte-plane shuffle and container
# --------------------------------------------------------------------------
def shuffle(data, stride):
    """De-interleave: plane 0, then plane 1, ... (inverse of unshuffle)."""
    if stride <= 1:
        return data
    return b"".join(data[k::stride] for k in range(stride))


def unshuffle(data, stride):
    if stride <= 1:
        return data
    out = bytearray(len(data))
    off = 0
    for k in range(stride):
        chunk = (len(data) - k + stride - 1) // stride
        out[k::stride] = data[off:off + chunk]
        off += chunk
    return bytes(out)


def is_packed(blob):
    return len(blob) >= HEADER_SIZE and blob[:4] == MAGIC


def raw_requested(args):
    """True when the build-script args contain the -raw opt-out switch."""
    return any(str(a).lower() == "-raw" for a in args)


def container_info(blob):
    if not is_packed(blob):
        raise Lz0Error("not a CPLZ container")
    raw_size, payload_size, stride = struct.unpack_from("<III", blob, 4)
    if raw_size == 0 or payload_size == 0 or payload_size > len(blob) - HEADER_SIZE:
        raise Lz0Error("corrupt CPLZ header")
    if stride < 1 or stride > 8:
        raise Lz0Error("bad CPLZ stride %d" % stride)
    return {"raw_size": raw_size, "payload_size": payload_size, "stride": stride}


def pack_blob(data, strides=DEFAULT_STRIDES, verify=True, level=DEFAULT_LEVEL):
    """Encode `data` into the smallest CPLZ container of the given strides."""
    if not data:
        raise Lz0Error("cannot pack empty blob")
    best = None
    for stride in strides:
        payload = encode_raw(shuffle(data, stride), level=level)
        if best is None or len(payload) < len(best[1]):
            best = (stride, payload)
    stride, payload = best
    if verify:
        if unshuffle(decode_raw(payload, len(data)), stride) != data:
            raise Lz0Error("self-check failed (encoder/decoder disagree)")
    blob = MAGIC + struct.pack("<III", len(data), len(payload), stride) + payload
    return blob, {"raw_size": len(data), "payload_size": len(payload), "stride": stride}


def unpack_blob(blob):
    """Decode a CPLZ container back into the original blob."""
    info = container_info(blob)
    payload = blob[HEADER_SIZE:HEADER_SIZE + info["payload_size"]]
    return unshuffle(decode_raw(payload, info["raw_size"]), info["stride"])


# --------------------------------------------------------------------------
# CLI
# --------------------------------------------------------------------------
def _main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 1
    cmd = argv[1]
    try:
        if cmd == "pack" and len(argv) >= 4:
            strides = DEFAULT_STRIDES
            level = DEFAULT_LEVEL
            rest = argv[4:]
            data = open(argv[2], "rb").read()
            if "--raw" in rest:
                open(argv[3], "wb").write(data)
                print("%s: %d bytes (unpacked)" % (argv[2], len(data)))
                return 0
            if "--stride" in rest:
                strides = (int(rest[rest.index("--stride") + 1]),)
            if "--level" in rest:
                level = int(rest[rest.index("--level") + 1])
            blob, info = pack_blob(data, strides, level=level)
            open(argv[3], "wb").write(blob)
            print("%s: %d -> %d bytes (%.1f%%, stride %d, level %d)"
                  % (argv[2], len(data), len(blob), 100.0 * len(blob) / len(data),
                     info["stride"], level))
            return 0
        if cmd == "unpack" and len(argv) == 4:
            data = open(argv[2], "rb").read()
            raw = unpack_blob(data) if is_packed(data) else data
            open(argv[3], "wb").write(raw)
            print("%s: %d -> %d bytes" % (argv[2], len(data), len(raw)))
            return 0
        if cmd == "info" and len(argv) == 3:
            data = open(argv[2], "rb").read()
            if is_packed(data):
                info = container_info(data)
                print("packed: raw=%d payload=%d stride=%d (%.1f%%)"
                      % (info["raw_size"], info["payload_size"], info["stride"],
                         100.0 * len(data) / info["raw_size"]))
            else:
                print("raw blob: %d bytes" % len(data))
            return 0
    except (OSError, Lz0Error, ValueError) as exc:
        print("lz0_enc: error: %s" % exc, file=sys.stderr)
        return 1
    print(__doc__)
    return 1


if __name__ == "__main__":
    raise SystemExit(_main(sys.argv))
