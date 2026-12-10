#!/usr/bin/env python3
"""lz0_enc.py - pure-Python LZ0 (bitstream v0.1) encoder plus the packed CPBL container.

Zero dependencies (stock Python 3 only). The table build scripts use this to
shrink the .DAT blobs; gmbxwc.c decodes them with the vendored LZ0 decoder
(third_party/lz0).

Container layout (little-endian):
    'CPLZ' | u32 raw_size | u32 payload_size | u32 stride | LZ0 v0.1 payload

`raw_size` is the size of the original blob. The payload decodes to the blob
with its bytes de-interleaved by `stride` (stride 1 = stored as-is); the
decoder re-interleaves to get the blob back. De-interleaving groups the
high-byte and low-byte halves of the mostly-16-bit tables, which compresses
much better than the raw byte stream.

Usage:
    python lz0_enc.py pack <input> <output> [--stride N] [--raw]
    python lz0_enc.py unpack <input> <output>
    python lz0_enc.py info <input>
"""

import struct
import sys

MAGIC = b"CPLZ"
HEADER_SIZE = 16
DEFAULT_STRIDES = (1, 2, 4)
MAX_CHAIN = 256
MAX_ELIAS = 1 << 29


class Lz0Error(ValueError):
    pass


# --------------------------------------------------------------------------
# Encoder (greedy match selection + one-byte lazy lookahead)
# --------------------------------------------------------------------------
class _BitWriter:
    def __init__(self):
        self.buf = bytearray()
        self.ctrl_pos = -1
        self.mask = 0

    def _new_ctrl(self):
        self.ctrl_pos = len(self.buf)
        self.buf.append(0)
        self.mask = 128

    def bit(self, value):
        if self.mask == 0:
            self._new_ctrl()
        if value:
            self.buf[self.ctrl_pos] |= self.mask
        self.mask >>= 1

    def byte(self, value):
        self.buf.append(value)

    def elias(self, value, inverted=0):
        k = value.bit_length() - 1
        for i in range(k - 1, -1, -1):
            self.bit(0)
            self.bit(((value >> i) & 1) ^ inverted)
        self.bit(1)

    def len_new(self, value):
        """Emit MatchNew length code for value = length - 1 (length >= 2)."""
        if value <= 7:
            x = value - 1
            self.bit((x >> 2) & 1)
            self.bit((x >> 1) & 1)
            self.bit(x & 1)
        else:
            self.bit(1)
            self.bit(1)
            self.bit(1)
            self.elias(value - 7)


def encode_raw(data):
    """Encode `data` as a raw LZ0 v0.1 stream (no container)."""
    n = len(data)
    if n == 0:
        raise Lz0Error("LZ0 cannot encode empty input")
    w = _BitWriter()
    heads = {}
    prev = [-1] * n
    last_off = 1

    def insert(p):
        if p + 3 <= n:
            h = data[p] | (data[p + 1] << 8) | (data[p + 2] << 16)
            prev[p] = heads.get(h, -1)
            heads[h] = p

    def find(p):
        if p + 3 > n:
            return 0, 0
        h = data[p] | (data[p + 1] << 8) | (data[p + 2] << 16)
        cand = heads.get(h, -1)
        best_len = best_off = 0
        limit = n - p
        chain = 0
        while cand >= 0 and chain < MAX_CHAIN:
            if best_len and data[cand + best_len] != data[p + best_len]:
                cand = prev[cand]
                chain += 1
                continue
            length = 3
            while length < limit and data[cand + length] == data[p + length]:
                length += 1
            if length > best_len:
                best_len, best_off = length, p - cand
                if length >= limit:
                    break
            cand = prev[cand]
            chain += 1
        return best_len, best_off

    def last_len(p, off):
        if off < 1 or off > p:
            return 0
        c = p - off
        limit = n - p
        length = 0
        while length < limit and data[c + length] == data[p + length]:
            length += 1
        return length

    def lit_run(start, end, prev_kind):
        if prev_kind is not None:
            w.bit(0)
        w.elias(end - start)
        w.buf.extend(data[start:end])

    pos = 0
    lit_start = 0
    prev_kind = None  # None | 'lit' | 'last' | 'new'

    while True:
        if pos >= n:
            if lit_start < pos:
                lit_run(lit_start, pos, prev_kind)
                prev_kind = "lit"
            w.bit(1)  # enter/continue the new-offset loop
            w.bit(0)  # EOF
            break

        best_len, best_off = find(pos)
        ll = last_len(pos, last_off)
        if ll >= 2 and ll > best_len - 1:
            best_len, best_off, use_last = ll, last_off, True
        else:
            use_last = False

        if best_len < 2:
            insert(pos)
            pos += 1
            continue

        insert(pos)
        if pos + 1 < n:  # one-byte lazy lookahead
            next_len, _ = find(pos + 1)
            next_last = last_len(pos + 1, last_off)
            if next_last >= 2 and next_last > next_len - 1:
                next_len = next_last
            if next_len > best_len + 1:
                pos += 1
                continue

        if lit_start < pos:
            lit_run(lit_start, pos, prev_kind)
            prev_kind = "lit"

        if use_last and prev_kind == "lit":
            w.bit(0)          # MatchLast
            w.elias(best_len)
            prev_kind = "last"
        else:
            w.bit(1)          # enter/continue the new-offset loop
            w.bit(1)          # this is a new offset
            msb = ((best_off - 1) >> 8) + 1
            w.elias(msb, inverted=1)
            w.byte(255 - ((best_off - 1) & 255))
            w.len_new(best_len - 1)
            last_off = best_off
            prev_kind = "new"

        for p in range(pos, pos + best_len):
            insert(p)
        pos += best_len
        lit_start = pos

    return bytes(w.buf)


# --------------------------------------------------------------------------
# Decoder (verification / unpacking outside the C library)
# --------------------------------------------------------------------------
class _BitReader:
    def __init__(self, data):
        self.data = data
        self.pos = 0
        self.ctrl = 0
        self.mask = 0

    def byte(self):
        if self.pos >= len(self.data):
            raise Lz0Error("truncated stream")
        value = self.data[self.pos]
        self.pos += 1
        return value

    def bit(self):
        self.mask >>= 1
        if not self.mask:
            self.ctrl = self.byte()
            self.mask = 128
        return 1 if (self.ctrl & self.mask) else 0

    def elias(self, inverted=0):
        value = 1
        while not self.bit():
            p = self.bit()
            if value >= MAX_ELIAS:
                raise Lz0Error("Elias gamma overflow")
            value = (value << 1) | (p ^ inverted)
        return value

    def len_new(self):
        x = (self.bit() << 2) | (self.bit() << 1) | self.bit()
        return x + 1 if x < 7 else 7 + self.elias()


def decode_raw(data, out_max=None):
    """Decode a raw LZ0 v0.1 stream."""
    if not data:
        raise Lz0Error("empty stream")
    r = _BitReader(data)
    out = bytearray()
    last_off = 1
    while True:
        length = r.elias()
        if out_max is not None and len(out) + length > out_max:
            raise Lz0Error("literal run exceeds out_max")
        if r.pos + length > len(data):
            raise Lz0Error("truncated literal run")
        out += data[r.pos:r.pos + length]
        r.pos += length

        if r.bit():
            while True:
                if not r.bit():
                    return bytes(out)
                msb = r.elias(inverted=1)
                off = msb * 256 - r.byte()
                if off < 1 or off > len(out):
                    raise Lz0Error("invalid match offset")
                last_off = off
                length = r.len_new() + 1
                _copy_match(out, off, length, out_max)
                if not r.bit():
                    break
        else:
            length = r.elias()
            _copy_match(out, last_off, length, out_max)
            if r.bit():
                while True:
                    if not r.bit():
                        return bytes(out)
                    msb = r.elias(inverted=1)
                    off = msb * 256 - r.byte()
                    if off < 1 or off > len(out):
                        raise Lz0Error("invalid match offset")
                    last_off = off
                    length = r.len_new() + 1
                    _copy_match(out, off, length, out_max)
                    if not r.bit():
                        break


def _copy_match(out, off, length, out_max):
    if off < 1 or off > len(out):
        raise Lz0Error("invalid match offset")
    if out_max is not None and len(out) + length > out_max:
        raise Lz0Error("match exceeds out_max")
    for _ in range(length):
        out.append(out[-off])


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


def pack_blob(data, strides=DEFAULT_STRIDES, verify=True):
    """Encode `data` into the smallest CPLZ container of the given strides."""
    if not data:
        raise Lz0Error("cannot pack empty blob")
    best = None
    for stride in strides:
        payload = encode_raw(shuffle(data, stride))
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
            rest = argv[4:]
            data = open(argv[2], "rb").read()
            if "--raw" in rest:
                open(argv[3], "wb").write(data)
                print("%s: %d bytes (unpacked)" % (argv[2], len(data)))
                return 0
            if "--stride" in rest:
                strides = (int(rest[rest.index("--stride") + 1]),)
            blob, info = pack_blob(data, strides)
            open(argv[3], "wb").write(blob)
            print("%s: %d -> %d bytes (%.1f%%, stride %d)"
                  % (argv[2], len(data), len(blob), 100.0 * len(blob) / len(data), info["stride"]))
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
