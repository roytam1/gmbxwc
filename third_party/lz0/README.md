# Vendored LZ0 decoder

## C decoder (`lz0dec_min.h`)

`lz0dec_min.h` is the single-header minimal LZ0 (bitstream v0.1) decompressor
from the LZ0 project, MIT licensed (see `LICENSE` in this directory).

- Upstream: https://github.com/seb3773/lz0
- File: `lz0/lz0dec_min.h`
- Version: 0.9.0 (LZ0 bitstream v0.1)
- Format specification: `docs/LZ0_FORMAT.md` upstream

### Local changes (keep this list in sync when re-vendoring)

Only portability changes; the decoding logic is untouched:

1. The `#include <stdint.h>` is replaced by a pre-VS2010 MSVC fallback that
   typedefs `int64_t`/`uint64_t` from `__int64` and defines `INT64_MAX`.
2. `1ULL << 29` became `((uint64_t)1 << 29)` so `gcc -std=c89 -pedantic` does
   not warn about C99 long-long constants.
3. Two declarations moved to the top of their blocks (C89 forbids mixed
   declarations and code) in `lz0dec_min_ex` and `lz0dec_min`.

Everything else, including function names, is upstream. `gmbxwc_lz0.c` is the
one translation unit in this repo that defines `LZ0DEC_IMPLEMENTATION`; all
other files only include the header for the prototypes.

## Python reference encoder/decoder (`lz0_ref.py`)

`lz0_ref.py` is upstream `python/lz0.py`, copied **verbatim** (no local
patches).

- Upstream commit: `b6bb59e` (2026-12-14), package version 0.9.0
- Used at build time only: `lz0_enc.py` loads it for `encode_raw()` and for the
  decoder that `pack_blob()` uses to self-check every stream it writes.
- Requires Python 3.7+ (`dataclasses`); it is not linked into the C library.
- Re-vendoring is a straight file copy; do not edit it here.

The bitstream is pinned to v0.1. The C decoder, this Python module and
`lz0_enc.py` must all be changed together if upstream ever changes the format.
