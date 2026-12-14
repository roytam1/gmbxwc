# Readme for LLM agents

- gmbxwc is a text encoding conversion library written in C89 (MBCS <-> UTF-16), plus Python table compilers and C test harnesses. Windows-only (`windows.h` for `BOOL`/`wchar_t`, `wchar_t` = UTF-16LE).

## Layout

| File | Purpose |
|---|---|
| `gmbxwc.c` / `gmbxwc.h` | The library. `InitCodePageConverter` / `FreeCodePageConverter` / `CodePage_MB2WC` / `CodePage_WC2MB`. `Init` accepts a raw blob or a packed `'CPLZ'` container and may own a decompressed copy |
| `gmbxwc_lz0.c` | The one translation unit that compiles the vendored LZ0 decoder (`#define LZ0DEC_IMPLEMENTATION`). Add it to every link that includes `gmbxwc.c` |
| `gmbxwc_norm.c` / `gmbxwc_norm.h` | Optional Unicode normalization runtime (NFC/NFD/NFKC/NFKD over UTF-16). `InitUnicodeNormalizer` / `FreeUnicodeNormalizer` / `NormalizeUTF16`; add to builds that use `NORM.DAT` |
| `gmbxwc_internal.h` | Internal `GmbxwcUnpackBlob()` shared by the codec, normalizer and DLL glues (not exported) |
| `third_party/lz0/` | Vendored LZ0 code (MIT): `lz0dec_min.h` (C decoder, local portability patches) and `lz0_ref.py` (upstream Python encoder/decoder, verbatim). See its `README.md`; bitstream v0.1, do not edit the codec logic |
| `lz0_enc.py` | Build-time `'CPLZ'` container on top of the vendored LZ0 Python codec: byte-plane shuffle, stride best-of 1/2/4 (`pack_blob`/`unpack_blob`), default level 6 |
| `gmb2wc.c` | Test harness MB -> WC: `gmb2wc <table.DAT> <in-mb> <out-utf16le-with-BOM>` |
| `gwc2mb.c` | Test harness WC -> MB: `gwc2mb <table.DAT> <in-utf16le> <out-mb>` (skips input BOM) |
| `cpbldump.c` | Table inspector: `cpbldump <table.DAT>` (dumps header, mode, lead table, trail windows) |
| `normtest.c` | Unicode normalization conformance harness: `normtest NORM.DAT unicode\NormalizationTest.txt` (403,420 checks, all four forms) |
| `build_cpbl_csv.py` | Compiles CSV/TXT tables (`CP9xx.TXT`, `HKSCS2K8.TXT`) -> packed `.DAT` (`-raw` for a plain blob). Multi-codepoint rows (HKSCS 1↔2) produce a `'CPB2'` blob |
| `build_cpbl_ucm.py` | Compiles ICU `.ucm` tables (`euc-jp-*.ucm`, `euc-tw-*.ucm`, `gb18030-*.ucm`, `ibm-*.ucm`) -> packed `.DAT` (`-raw` optional). Multi-codepoint `|0` rows (two `<U...>` tags) also produce a `'CPB2'` blob |
| `build_cpbl_nls.py` | Compiles Windows `.nls` files (`c_*.nls`) -> packed `.dat` (`-raw` optional; codepage + defchar from the NLS header) |
| `build_cpbl_norm.py` | Compiles `unicode/UnicodeData.txt` + `CompositionExclusions.txt` -> packed `NORM.DAT` (Unicode normalization sections) |
| `unicode/` | Vendored Unicode 18.0.0 UCD sources (`UnicodeData.txt`, `CompositionExclusions.txt`, `NormalizationTest.txt`, license). See its `README.md` |
| `NORM.DAT` | Tracked normalization blob (`'NORM'` magic, `CPLZ`-packed); embedded as resource 2000 / bundle `kind=1` |
| `mkdat.bat` | Source of truth for every table build invocation (style, cp id, defchar). Re-run it to regenerate tables |
| `gmbxwc_dll.c` | `gmbxwc.dll` glue: `DllMain`, resource lookup, dense-index API (links engine from `gmbxwc.c`) |
| `gmbxwc.rc` | Embeds all 20 packed `.DAT`/`.dat` tables as `CPBL` resources, ID = `1000 + index`, plus `NORM` resource 2000. Keep the table order/IDs in sync with `g_tables[]` in `gmbxwc_dll.c` |
| `gmbxwc.def` | DLL export list (also covers MSVC `lib /def` import-lib creation) |
| `gmbxwc_import.h` | Consumer header for implicit linking: forces `GMBXWC_USE_DLL`, includes `gmbxwc.h` and `gmbxwc_norm.h`. Link `libgmbxwc.a` (MinGW) or the MSVC import lib |
| `gmbxwc_dynload.h` | `PFN_*` typedefs for all 14 exports + `GmbxwcApi` table + `GmbxwcApi_Load(hDll, &api)` (`GetProcAddress`, cdecl). Own the `HMODULE`; free ctxs before `FreeLibrary` |
| `mkdll.bat` | Builds `gmbxwc.dll` + `libgmbxwc.a`: `windres` then `gcc -shared`. Built `gmbxwc.dll` / `*.a` / `*_res.o` are local artifacts, like `*.exe` |
| `dll_add_cpbl.py` | Appends a new table to the DLL: `python dll_add_cpbl.py <table.DAT> <codepage> "<display name>" [--no-build]` — validates the blob header, appends to `g_tables[]` + `gmbxwc.rc` (append-only), re-packs the bundle, rebuilds, smoke-checks the count |
| `gmbxwc_ext.c` | `gmbxwc_ext.dll` glue: identical API, blobs + inventory from external `gmbxwc.dat` (no compiled table). Never link with `gmbxwc_dll.c` |
| `build_cpbl_bundle.py` | Packs `g_tables[]` from `gmbxwc_dll.c` into `gmbxwc.dat` (default output = the name the ext DLL auto-loads). Records hold packed or raw blobs; each is validated after unpacking |
| `mkext.bat` | Builds `gmbxwc_ext.dll` (`cl /LD`, ext source first for the output name). `gmbxwc.dat` / `gmbxwc_ext.dll` are local artifacts — regenerate, don't commit |
| `*.TXT` / `*.ucm` / `*.nls` | Tracked table sources. `*.DAT` / `*.dat` = tracked compiled output |

## Toolchain

- `gcc`, `gdb`, `mingw32-make` live in `C:\msys64\mingw64\bin`; prepend to `$env:Path` before use. No Makefile — compile directly, e.g. `gcc -o gmb2wc.exe gmb2wc.c gmbxwc.c gmbxwc_lz0.c` (add `gmbxwc_norm.c` for normalization).
- Table scripts need stock Python 3.7+ only (`struct`, `csv`, plus the local `lz0_enc.py` and its vendored codec; no third-party deps).
- `*.exe`, `*.obj`, `*.ilk`, `*.pdb` in the working tree are local build artifacts — do not commit them. `*.DAT`/`*.dat` sources and outputs ARE tracked, so keep them in sync when tables change.

## Core API (`gmbxwc.h`, C89)

```c
CodePageContext* InitCodePageConverter(const unsigned char* blob_data); /* mallocs ctx; caller keeps a RAW blob alive */
void FreeCodePageConverter(CodePageContext* ctx);                        /* frees ctx and any owned decompressed blob */
unsigned long CodePage_MB2WC(const CodePageContext* ctx, const unsigned char* src, unsigned long src_len,
                             wchar_t* dest, unsigned long dest_max, BOOL* lpbUnmapped);
unsigned long CodePage_WC2MB(const CodePageContext* ctx, const wchar_t* src, unsigned long src_len,
                             unsigned char* dest, unsigned long dest_max, BOOL* lpbUnmapped);
```

- Conventions: C89 (declarations at block top, no `//` reliance, no mixed declarations/code). Keep new C code C89-clean.
- Two-pass usage (as in `gmb2wc.c`/`gwc2mb.c`): call with `dest=NULL, dest_max=0` to query size, allocate, then call again. `dest_max` is in elements, not bytes.
- Packed blobs: when `blob_data` starts with the `'CPLZ'` container magic, `Init` decodes it into `ctx->owned_blob` (malloc'd) and points every table at that copy; `Free` releases it. Raw blobs are still zero-copy (`owned_blob == NULL`). A packed blob that fails to decode makes `Init` return `NULL`. Direct core users pay one buffer (up to ~309 KB for EUCTW) and one decode (~0.2–0.7 ms) per context; the DLL glues decode once per index into a shared cache, so contexts and one-shot calls there do not pay this repeatedly.
- Surrogates: MB2WC emits surrogate pairs for codepoints > U+FFFF; WC2MB folds surrogate pairs back to a flat codepoint.
- Unmapped handling: MB2WC emits U+FFFD; WC2MB emits `ctx->def_char` (per-table default, `0x3F` for stateless/GB18030, `0x6F` for EBCDIC). Both set `*lpbUnmapped=TRUE` when non-NULL.
- `CodePageContext.is_valid` must be checked after init. The `#if 0` sample in `gmbxwc.h` references a stale API (`LoadExternalCodePageBlob`, struct-by-value init) — do not copy it.

## Unicode normalization (`gmbxwc_norm.h`, C89)

```c
GmbxwcNormalizer* InitUnicodeNormalizer(const unsigned char* blob); /* packed or plain NORM */
void FreeUnicodeNormalizer(GmbxwcNormalizer* norm);
unsigned long NormalizeUTF16(const GmbxwcNormalizer* norm, const wchar_t* src, unsigned long src_len,
                             unsigned long form, wchar_t* dest, unsigned long dest_max);
```

- Forms: `GMBXWC_NFC` / `GMBXWC_NFD` / `GMBXWC_NFKC` / `GMBXWC_NFKD`; pass exactly one. Output can expand (NFKD of U+FDFA is 18 codepoints) or shrink, so use the two-pass sizing call (`dest = NULL` returns the unit count).
- The blob (`NORM.DAT`, magic `'NORM'`, `CPLZ`-packed) stores fully expanded canonical and compatibility sequences, CCC entries, and prefiltered composition pairs. Hangul syllables are algorithmic. Unpaired surrogates pass through.
- DLLs: `CodePage_CreateNormalizer()` needs no blob; `gmbxwc.dll` loads resource 2000 type `"NORM"`, `gmbxwc_ext.dll` loads the bundle's `kind=1` record. Both cache the decoded data until unload.
- Conformance: `unicode/NormalizationTest.txt` (Unicode 18.0.0) passes all 403,420 checks against the C normalizer.

## Table (.DAT blob) format

- 40-byte little-endian `CodePageHeader`: magic, code_page, off_windows, off_pool, off_dir, off_pages, off_extra, extra_count, is_32bit_pool, def_char. `'CPB2'` uses `CodePageHeaderV2`: the same 40 bytes plus `off_expansions`/`expansion_count` (48-byte header, SBCS at +48, lead at +560). Payload order: SBCS table (256 x u16) + DBCS lead table (256 x u16) + `ResourceTrailWindow` array (8 B each: min_trail, max_trail, action_type 0=leaf/2=intermediate, pool_offset) + trail pool (u16, or u32 if non-BMP entries exist) + WC2MB directory (256 x u16) + deduped WC2MB pages (512 B each) + extra table (+ `CodePageExpansion` array for `'CPB2'`).
- `ExtBMapping` entries are **8 bytes** in the blob (`unicode u32`, `mb_val u16`, 2 bytes padding) to match the C struct; the builders write `<IHH`. `GB18030Range` entries are 12 bytes.
- Four blob magics: three engine modes plus `'CPB2'` (a `'CPBL'` variant with 1 MB → 2 codepoint exceptions):
  - `'CPBL'` stateless DBCS/trie (1–4 byte seqs; intermediate nodes recurse): CP932/936/949/950/951, EUC-JP (21932), EUC-TW (21950), NLS 20000–20005/20932. Non-BMP mappings live in the `ExtBMapping` extra table (binary-searched).
  - `'CPB2'` same engine as `'CPBL'` plus `CodePageExpansion` entries (`mb_val u16`, `cp1 u16`, `cp2 u16`, `reserved u16`, 8 B each). `MB2WC` emits both BMP codepoints; `WC2MB` matches `cp1`+`cp2` before the normal page lookup. Used by CP951 for the four HKSCS-2008 `<00CA,0304>`-style mappings. Old libraries reject `'CPB2'` (`is_valid=0`).
  - `'GB18'` GB18030 (CP54936): 1/2-byte via trie + 4-byte algorithmic index `(b1-0x81)*12600+(b2-0x30)*1260+(b3-0x81)*10+(b4-0x30)` + binary-searched `GB18030Range` extra table.
  - `'C219'` stateful EBCDIC (SO=`0x0E`/`SI=0x0F` switching, SBCS table + DBCS-first-byte table): CP21930/21933/21935/21937/21939. No `ExtB`/GB ranges.
- WC2MB reverse lookup is a 2-tier page table (256-entry directory into deduped 256-entry pages) + ExtB binary search / GB18030 range math on miss.

### Packed container (`'CPLZ'`, produced by `lz0_enc.py`, decoded by `gmbxwc.c`)

- 16-byte header: magic `'CPLZ'`, u32 `raw_size` (size of the blob below), u32 `payload_size`, u32 `stride` (1/2/4/8), then a raw LZ0 v0.1 bitstream (lz0dec_min).
- The payload decodes to `raw_size` bytes: the blob with its bytes de-interleaved by `stride` (`blob[k::stride]` concatenated, stride 1 = as-is). `Init` re-interleaves after decoding. The transform is a pure permutation, so the decoded blob is byte-identical to the plain format.
- Stride 2 is the common winner (u16 little-endian tables: separate high/low byte planes); Hong Kong Big5 and EUC-TW prefer 4. `pack_blob()` tries 1/2/4, encodes with upstream's reference codec at level 6 and keeps the smallest; it decodes and compares the winner before returning.
- The header carries both sizes because `Init` only gets a pointer; `lz0dec_min_ex` needs an explicit input length and output cap. `comp_size` is also the decoder's input bound.

## Building tables

```bat
python build_cpbl_csv.py <in.TXT> <out.DAT> -stateless -bin <cp_id> <def_char> [-raw]
python build_cpbl_ucm.py <in.ucm> <out.DAT> {-stateless|-ebcdic|-gb18030} -bin <cp_id> <def_char> [-raw]
python build_cpbl_nls.py <in.nls> <out.dat> [-raw]
```

- `-bin` writes the packed `'CPLZ'` blob; `-raw` (optional trailing arg) writes the plain blob instead; `-c` emits the plain blob as a C array (never packed). `def_char` is hex, e.g. `0x3f`.
- A source row whose Unicode field has two codepoints becomes a `'CPB2'` expansion entry instead of a pool/page mapping: CSV uses space/comma separated values (`0x00CA 0x0304`), UCM uses two `<U...>` tags on a roundtrip `|0` row. More than two, a non-BMP member, or a non-`|0` UCM row is a build error. Only CP951 has such rows today.
- `lz0_enc.py` is pure Python; `pack_blob()` self-checks by decoding and comparing before returning. A full `mkdat.bat` run takes about a minute because each table is encoded for 1/2/4 strides.
- UCM `|0`/`|3` rows feed decode, `|0`/`|1` rows feed encode; NLS builds derive everything from the NLS header (no style/cp args).
- After changing a generator, regenerate via `mkdat.bat` and sanity-check with `cpbldump` + a `gmb2wc`/`gwc2mb` round-trip (sample inputs: `106z*.txt` = MB fixtures, `106z-wc.txt` = UTF-16 fixture).

## DLL (`gmbxwc.dll`) and dense-index API

- The DLL embeds all 20 tables; users never touch blobs/paths. The integer identifier is the dense 0-based index into this fixed order (same as `mkdat.bat`): 0=CP932, 1=CP936, 2=CP949, 3=CP950, 4=CP951(HKSCS2K8), 5=GB18030(54936), 6=IBM937, 7=IBM939, 8=IBM930, 9=IBM933, 10=IBM935, 11=EUCJP(21932), 12=EUCTW(21950), 13–18=`c_20000`–`c_20005`, 19=`c_20932`. Never reorder; append only.

```c
unsigned long CodePage_EmbeddedCount(void);                                     /* == 20 */
BOOL CodePage_EmbeddedInfo(unsigned long index, EmbeddedTableInfo* p_info);    /* code_page + blob_name + display_name */
BOOL CodePage_FindIndexForCodePage(unsigned long code_page, unsigned long* p_index); /* 932 -> 0, 54936 -> 5 ... */
CodePageContext* CodePage_CreateConverter(unsigned long index);                /* NULL if bad index; free with FreeCodePageConverter */
unsigned long CodePage_IndexedMB2WC(unsigned long index, ...);                 /* one-shot: temp ctx per call */
unsigned long CodePage_IndexedWC2MB(unsigned long index, ...);                 /* one-shot: temp ctx per call */
```

- `GMBXWC_API` in `gmbxwc.h` expands to `dllexport`/`dllimport`/empty via `GMBXWC_BUILD_DLL` / `GMBXWC_USE_DLL`; static tool builds are unaffected. Consumers define `GMBXWC_USE_DLL` and link `libgmbxwc.a` (MinGW) or build an import lib from `gmbxwc.def` (MSVC).
- Resources hold the packed `'CPLZ'` tables, so the DLL carries ~1.1 MB instead of ~2.4 MB. `LockedBlobByIndex` cannot read the compressed header; it validates the container bounds (magic, `raw_size`, `payload_size` vs resource size, `stride`) and `Init` does the rest.
- `SharedBlobByIndex` decodes a packed resource once per index into `g_decoded[]` (lazy, under a `CRITICAL_SECTION`) and every context and one-shot call then points at that shared plain copy. RAM is the sum of the decoded tables actually used (up to 2.34 MB) and is released at unload.
- NORM is a separate resource (type `"NORM"`, ID 2000) decoded once into `g_norm_decoded` by `SharedNormBlob`; `CodePage_CreateNormalizer()` uses it and returns NULL when the resource is missing or bad.
- Lifetime: resource blobs live as long as the DLL is loaded — free every ctx before unloading. One-shot wrappers are thread-safe (fresh ctx per call) but only allocate a ctx: the first use of an index pays the decode, later calls reuse the cache. `CreateConverter` is still preferred for loops.
- Verified ground truths (re-check after engine changes): `CP950.DAT` decodes `106z-cp950.txt` byte-identical to Python `cp950`; `GB18030.DAT` round-trips `A+U+4E2D+U+20000` vs Python `gb18030`; `IBM937.DAT` round-trips `106z-ibm937.txt` byte-exact; all 20 packed tables give the same MB2WC/WC2MB results as their unpacked form for every 1-byte and 2-byte input and every BMP codepoint; CP951 (`'CPB2'`) round-trips `88 62 ↔ U+00CA U+0304`, `88 64 ↔ U+00CA U+030C`, `88 A3 ↔ U+00EA U+0304`, `88 A5 ↔ U+00EA U+030C`, keeps `U+00CA → 88 66`, and all 1,713 `ExtB` entries round-trip (`U+25857 ↔ FE F4`); `gcc -std=c89 -pedantic -Wall` is warning-free for `gmbxwc.c`/`gmbxwc_lz0.c`/`gmbxwc_norm.c`/`gmbxwc_dll.c`/`gmbxwc_ext.c`.

## External-bundle DLL (`gmbxwc_ext.dll`, same API, `gmbxwc_ext.c` only)

- Same 6 dense-index functions; inventory (codepage, blob name, display name) is stored IN the bundle, not compiled in. Missing/corrupt bundle ⇒ `EmbeddedCount()==0`, `Info`/`FindIndex` FALSE, `CreateConverter` NULL, one-shots 0.
- Bundle `gmbxwc.dat` (little-endian, version 2): magic `'CPBX'`, version u32 `=2`, count u32, then count × 112 B records (`kind u32`, `code_page u32`, `blob_offset u32`, `blob_size u32`, `blob_name[32]`, `display_name[64]`), then the blobs. `kind 0` = codepage (these come first and form the dense index; `g_cp_count`), `kind 1` = NORM (`code_page = 0`, at most one). Version 1 bundles (108 B records, all codepages) are still accepted. Built with `python build_cpbl_bundle.py [output]` (inventory parsed from `gmbxwc_dll.c`; `NORM.DAT` is appended when present).
- Auto-load on first use: DLL directory first, then CWD; whole file read once, kept until unload (free ctxs + drop info strings before unloading). Thread-safe via `CRITICAL_SECTION` from `DllMain`; lazy retry if the file appears later.
- Build with `mkext.bat` (`gmbxwc_ext.dll = gmbxwc_ext.c + gmbxwc.c + gmbxwc_lz0.c + gmbxwc_norm.c`); `dll_add_cpbl.py` re-packs the bundle automatically, so no source change is needed there when tables are added.

## Known engine fixes (do not regress)

- `InitCodePageConverter` must map `sbcs_table = blob+header_size`, `dbcs/lead_table = blob+header_size+512` (`header_size` 40 for `'CPBL'`/`'GB18'`/`'C219'`, 48 for `'CPB2'`). (It previously left `sbcs_table=NULL` for `CPBL`/`GB18`, crashing MB2WC on any single byte, and pointed the lead table at the SBCS table.)
- Packed blobs: detect `'CPLZ'` before casting the header, decode into a fresh buffer, restore the byte-plane order for stride > 1, and store the buffer in `ctx->owned_blob` (released by `FreeCodePageConverter`). The raw path must stay zero-copy. `CreateConverter` in both DLL glues must verify `ctx->code_page` against the inventory after decoding, because a packed blob cannot be checked before it is decoded.
- `ExtBMapping` entries are 8 bytes (`u32` + `u16` + 2 pad); the builders must pack `<IHH`. The old 6-byte pack (`<IH`) silently broke non-BMP `WC2MB` for every `ExtB` table (only CP951 had one).
- `'CPB2'`: 48-byte header; SBCS/lead at `+48`/`+560`. `MB2WC` checks the 2-byte sequence against `ctx->expansions` and emits both codepoints; `WC2MB` must consume the following unit when `cp1` and `cp2` both match. `expansion_count == 0` must stay on the untouched hot path.
- Normalization: `NORM.DAT` sequences must be fully expanded (runtime never recurses), composition pairs must exclude `CompositionExclusions.txt` plus non-starter decompositions, and Hangul (`U+AC00–U+D7A3`) must stay algorithmic. The C normalizer must keep passing all 403,420 `NormalizationTest.txt` checks; regenerate the blob with `build_cpbl_norm.py` when the UCD version moves.
- GB18030 4-byte supplementary plane is algorithmic, not table-driven: the UCM only lists BMP 4-byte rows (197 ranges, max index 39393). MB2WC falls back to `cp = idx - 189000 + 0x10000` for `189000 <= idx` with result `<= U+10FFFF` (`GB18030_SUPP_INDEX_BASE` = index of bytes `90 30 81 30` ↔ U+10000); WC2MB encodes `U+10000–U+10FFFF` the same way. Indices below the base that miss the table stay U+FFFD.
