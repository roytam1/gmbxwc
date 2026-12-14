/* gmbxwc_ext.c - gmbxwc_ext.dll external-bundle glue (C89).
 *
 * Same dense 0-based index API as gmbxwc_dll.c (declared in gmbxwc.h),
 * but the CPBL blobs AND the inventory come from a single external
 * bundle file instead of Windows resources. The bundle (default
 * gmbxwc.dat, built with build_cpbl_bundle.py from the g_tables[]
 * inventory in gmbxwc_dll.c) is auto-loaded on first use: first from the
 * directory holding this DLL, then from the current directory.
 *
 * Bundle layout (all integers little-endian):
 *   offset 0 : magic 4s 'CPBX', version u32 (=1), count u32
 *   offset 12: count directory entries, 108 bytes each:
 *              code_page u32, blob_offset u32 (from file start),
 *              blob_size u32, blob_name char[32] (NUL-terminated),
 *              display_name char[64] (NUL-terminated, UTF-8)
 *   then the raw CPBL blobs back to back.
 *
 * Minimal-memory model: loading the bundle reads only the header plus
 * the directory (~2 KB). Each table blob is read from disk on the first
 * use of its index, decoded once if packed, and the plain bytes are cached;
 * tables never used stay on disk. Every context then points at that shared
 * decoded copy, so repeated CreateConverter and one-shot calls cost no extra
 * decode or RAM. Enumeration (Count/Info/FindIndex) never touches blob
 * bytes. Cached blobs are released together at unload, so free every ctx
 * with FreeCodePageConverter (and stop using info strings) BEFORE unloading
 * the DLL.
 *
 * This file keeps NO compiled-in table. If the bundle is missing or fails
 * validation, CodePage_EmbeddedCount returns 0 and every other entry point
 * behaves as if the index were out of range (Info/FindIndex FALSE,
 * CreateConverter NULL, one-shot wrappers 0). A blob that fails its own
 * validation on first load makes only its own index unusable.
 *
 * NEVER link this file together with gmbxwc_dll.c: both define DllMain
 * and the same API entry points. gmbxwc_ext.dll = gmbxwc.c + this file.
 */
#include "gmbxwc.h"
#include "gmbxwc_norm.h"
#include "gmbxwc_internal.h"
#include <stdio.h>
#include <string.h>

#define GMBXWC_BUNDLE_NAME "gmbxwc.dat"
#define GMBXWC_BUNDLE_MAGIC 0x58425043UL /* 'CPBX' */
#define GMBXWC_BUNDLE_VERSION 2UL
#define GMBXWC_BUNDLE_MAX_TABLES 256UL
#define GMBXWC_BUNDLE_NAME_LEN 32
#define GMBXWC_BUNDLE_DISP_LEN 64
#define GMBXWC_BUNDLE_HDR_LEN 12
#define GMBXWC_BUNDLE_KIND_CP 0UL
#define GMBXWC_BUNDLE_KIND_NORM 1UL
#define GMBXWC_BUNDLE_DIR_REC_V1 (12 + GMBXWC_BUNDLE_NAME_LEN + GMBXWC_BUNDLE_DISP_LEN)
#define GMBXWC_BUNDLE_DIR_REC_V2 (16 + GMBXWC_BUNDLE_NAME_LEN + GMBXWC_BUNDLE_DISP_LEN)
#define GMBXWC_BUNDLE_OFF_KIND 0
#define GMBXWC_BUNDLE_OFF_CP 4
#define GMBXWC_BUNDLE_OFF_BLOB_OFF 8
#define GMBXWC_BUNDLE_OFF_BLOB_SIZE 12
#define GMBXWC_BUNDLE_OFF_NAME 16
#define GMBXWC_BUNDLE_OFF_DISP (16 + GMBXWC_BUNDLE_NAME_LEN)
#define GMBXWC_BUNDLE_V1_OFF_CP 0
#define GMBXWC_BUNDLE_V1_OFF_BLOB_OFF 4
#define GMBXWC_BUNDLE_V1_OFF_BLOB_SIZE 8
#define GMBXWC_BUNDLE_V1_OFF_NAME 12
#define GMBXWC_BUNDLE_V1_OFF_DISP (12 + GMBXWC_BUNDLE_NAME_LEN)

/* One directory entry plus its on-demand blob cache. */
typedef struct {
    unsigned long kind; /* 0 = codepage table, 1 = normalization data */
    unsigned long code_page;
    unsigned long blob_offset;
    unsigned long blob_size;
    char blob_name[GMBXWC_BUNDLE_NAME_LEN];
    char display_name[GMBXWC_BUNDLE_DISP_LEN];
    unsigned char* blob; /* NULL until first use; then the decoded (plain) blob */
} TableSlot;

static HINSTANCE g_hExtInstance = NULL;
static CRITICAL_SECTION g_cs;
static int g_cs_ready = 0;
static TableSlot* g_slots = NULL;
static unsigned long g_table_count = 0; /* total records, kind 0 first */
static unsigned long g_cp_count = 0;    /* dense codepage index size */
static unsigned long g_norm_slot = 0xFFFFFFFFUL;
static char g_bundle_path[MAX_PATH];
static int g_have_path = 0;

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    unsigned long i;
    (void)lpvReserved;
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_hExtInstance = hinstDLL;
        InitializeCriticalSection(&g_cs);
        g_cs_ready = 1;
        /*DisableThreadLibraryCalls(hinstDLL);*/
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        if (g_slots != NULL) {
            for (i = 0; i < g_table_count; i++) {
                if (g_slots[i].blob != NULL) {
                    free(g_slots[i].blob);
                    g_slots[i].blob = NULL;
                }
            }
            free(g_slots);
            g_slots = NULL;
            g_table_count = 0;
            g_cp_count = 0;
            g_norm_slot = 0xFFFFFFFFUL;
            g_have_path = 0;
        }
        if (g_cs_ready) {
            DeleteCriticalSection(&g_cs);
            g_cs_ready = 0;
        }
    }
    return TRUE;
}

static unsigned long ReadU32LE(const unsigned char* p) {
    return ((unsigned long)p[0])
         | ((unsigned long)p[1] << 8)
         | ((unsigned long)p[2] << 16)
         | ((unsigned long)p[3] << 24);
}

/* out[] = directory of this DLL + "\" + bundle name; "" on failure. */
static void BuildBundlePath(char* out, unsigned long out_len) {
    DWORD len;
    DWORD i;
    unsigned long dir_len;
    unsigned long name_len;
    out[0] = '\0';
    if (g_hExtInstance == NULL || out_len == 0) {
        return;
    }
    len = GetModuleFileNameA(g_hExtInstance, out, MAX_PATH);
    if (len == 0 || len >= (DWORD)MAX_PATH) {
        out[0] = '\0';
        return;
    }
    out[len] = '\0';
    i = len;
    while (i > 0 && out[i - 1] != '\\' && out[i - 1] != '/' && out[i - 1] != ':') {
        i--;
    }
    dir_len = (unsigned long)i;
    name_len = (unsigned long)strlen(GMBXWC_BUNDLE_NAME);
    if (dir_len + name_len + 1 > out_len) {
        out[0] = '\0';
        return;
    }
    memcpy(out + dir_len, GMBXWC_BUNDLE_NAME, name_len + 1);
}

/* Reads only the header plus the directory (~2 KB); blob bytes stay on
   disk until LoadTableBlob. Caller must hold g_cs (or run lock-free
   pre-DllMain for static links). Returns 1 with g_slots/g_table_count
   published, 0 on any failure (nothing stored). */
static int TryLoadBundle(void) {
    char path[MAX_PATH];
    FILE* fp;
    long fsize;
    unsigned long file_len;
    unsigned char hdr[GMBXWC_BUNDLE_HDR_LEN];
    unsigned long version;
    unsigned long rec_len;
    unsigned long count;
    unsigned long dir_len;
    unsigned char* dir;
    TableSlot* slots;
    unsigned long i;
    const unsigned char* e;
    unsigned long kind;
    unsigned long cp;
    unsigned long off;
    unsigned long sz;
    const char* nm;
    const char* dsp;
    int seen_norm = 0;
    unsigned long cp_count = 0;
    unsigned long norm_slot = 0xFFFFFFFFUL;
    if (g_slots != NULL) {
        return 1;
    }
    BuildBundlePath(path, MAX_PATH);
    fp = NULL;
    if (path[0] != '\0') {
        fp = fopen(path, "rb");
    }
    if (fp == NULL) {
        fp = fopen(GMBXWC_BUNDLE_NAME, "rb"); /* current-directory fallback */
    }
    if (fp == NULL) {
        return 0;
    }
    fseek(fp, 0, SEEK_END);
    fsize = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (fsize < (long)GMBXWC_BUNDLE_HDR_LEN) {
        fclose(fp);
        return 0;
    }
    file_len = (unsigned long)fsize;
    if (fread(hdr, 1, GMBXWC_BUNDLE_HDR_LEN, fp) != GMBXWC_BUNDLE_HDR_LEN) {
        fclose(fp);
        return 0;
    }
    version = ReadU32LE(hdr + 4);
    if (ReadU32LE(hdr) != GMBXWC_BUNDLE_MAGIC || (version != 1 && version != 2)) {
        fclose(fp);
        return 0;
    }
    rec_len = (version == 1) ? GMBXWC_BUNDLE_DIR_REC_V1 : GMBXWC_BUNDLE_DIR_REC_V2;
    count = ReadU32LE(hdr + 8);
    if (count == 0 || count > GMBXWC_BUNDLE_MAX_TABLES) {
        fclose(fp);
        return 0;
    }
    dir_len = count * rec_len;
    if (GMBXWC_BUNDLE_HDR_LEN + dir_len > file_len) {
        fclose(fp);
        return 0;
    }
    dir = (unsigned char*)malloc(dir_len);
    if (dir == NULL) {
        fclose(fp);
        return 0;
    }
    if (fread(dir, 1, dir_len, fp) != dir_len) {
        free(dir);
        fclose(fp);
        return 0;
    }
    fclose(fp);
    slots = (TableSlot*)malloc(count * sizeof(TableSlot));
    if (slots == NULL) {
        free(dir);
        return 0;
    }
    for (i = 0; i < count; i++) {
        e = dir + i * rec_len;
        if (version == 1) {
            kind = GMBXWC_BUNDLE_KIND_CP;
            cp = ReadU32LE(e + GMBXWC_BUNDLE_V1_OFF_CP);
            off = ReadU32LE(e + GMBXWC_BUNDLE_V1_OFF_BLOB_OFF);
            sz = ReadU32LE(e + GMBXWC_BUNDLE_V1_OFF_BLOB_SIZE);
            nm = (const char*)(e + GMBXWC_BUNDLE_V1_OFF_NAME);
            dsp = (const char*)(e + GMBXWC_BUNDLE_V1_OFF_DISP);
        } else {
            kind = ReadU32LE(e + GMBXWC_BUNDLE_OFF_KIND);
            cp = ReadU32LE(e + GMBXWC_BUNDLE_OFF_CP);
            off = ReadU32LE(e + GMBXWC_BUNDLE_OFF_BLOB_OFF);
            sz = ReadU32LE(e + GMBXWC_BUNDLE_OFF_BLOB_SIZE);
            nm = (const char*)(e + GMBXWC_BUNDLE_OFF_NAME);
            dsp = (const char*)(e + GMBXWC_BUNDLE_OFF_DISP);
        }
        if (kind != GMBXWC_BUNDLE_KIND_CP && kind != GMBXWC_BUNDLE_KIND_NORM) {
            free(slots);
            free(dir);
            return 0;
        }
        if (kind == GMBXWC_BUNDLE_KIND_CP && seen_norm) {
            free(slots); /* codepage records must form the dense prefix */
            free(dir);
            return 0;
        }
        if (kind == GMBXWC_BUNDLE_KIND_NORM) {
            if (seen_norm || norm_slot != 0xFFFFFFFFUL) {
                free(slots);
                free(dir);
                return 0;
            }
            seen_norm = 1;
            norm_slot = i;
        }
        if (memchr(nm, '\0', GMBXWC_BUNDLE_NAME_LEN) == NULL) {
            free(slots);
            free(dir);
            return 0;
        }
        if (memchr(dsp, '\0', GMBXWC_BUNDLE_DISP_LEN) == NULL) {
            free(slots);
            free(dir);
            return 0;
        }
        if (sz < GMBXWC_PACKED_HDR_SIZE || off > file_len || sz > file_len - off) {
            free(slots);
            free(dir);
            return 0;
        }
        slots[i].kind = kind;
        slots[i].code_page = cp;
        slots[i].blob_offset = off;
        slots[i].blob_size = sz;
        memcpy(slots[i].blob_name, nm, GMBXWC_BUNDLE_NAME_LEN);
        memcpy(slots[i].display_name, dsp, GMBXWC_BUNDLE_DISP_LEN);
        slots[i].blob = NULL;
        if (kind == GMBXWC_BUNDLE_KIND_CP) {
            cp_count++;
        }
    }
    free(dir);
    if (path[0] != '\0') {
        strcpy(g_bundle_path, path);
    } else {
        strcpy(g_bundle_path, GMBXWC_BUNDLE_NAME);
    }
    g_have_path = 1;
    g_slots = slots;
    g_table_count = count;
    g_cp_count = cp_count;
    g_norm_slot = norm_slot;
    return 1;
}

static int EnsureBundleLoaded(void) {
    int ok;
    if (g_slots != NULL) {
        return 1;
    }
    if (!g_cs_ready) {
        return TryLoadBundle(); /* static-link edge: no DllMain, no lock */
    }
    EnterCriticalSection(&g_cs);
    ok = TryLoadBundle();
    LeaveCriticalSection(&g_cs);
    return ok;
}

/* Reads and validates one table blob from disk. The slot must already be
   published; no locking here. Returns malloc'd bytes or NULL. */
/* Reads the raw directory entry bytes (packed or plain) from disk. */
static unsigned char* ReadSlotBytes(const TableSlot* s) {
    FILE* fp;
    unsigned char* buf;
    fp = fopen(g_bundle_path, "rb");
    if (fp == NULL) {
        return NULL;
    }
    buf = (unsigned char*)malloc(s->blob_size);
    if (buf == NULL) {
        fclose(fp);
        return NULL;
    }
    fseek(fp, (long)s->blob_offset, SEEK_SET);
    if (fread(buf, 1, s->blob_size, fp) != s->blob_size) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    return buf;
}

static unsigned char* ReadBlobBytes(const TableSlot* s) {
    unsigned char* buf;
    const CodePageHeader* h;
    buf = ReadSlotBytes(s);
    if (buf == NULL) {
        return NULL;
    }
    /* Packed table: blob_size covers the container, so bound-check the header
       here; LoadTableBlob decodes it and rejects a bad stream. */
    if (ReadU32LE(buf) == GMBXWC_PACKED_MAGIC) {
        unsigned long raw_size = ReadU32LE(buf + 4);
        unsigned long payload_size = ReadU32LE(buf + 8);
        unsigned long stride = ReadU32LE(buf + 12);
        if (s->blob_size < GMBXWC_PACKED_HDR_SIZE
            || raw_size < (unsigned long)sizeof(CodePageHeader)
            || payload_size == 0
            || payload_size > s->blob_size - GMBXWC_PACKED_HDR_SIZE
            || stride < 1 || stride > 8) {
            free(buf);
            return NULL;
        }
        return buf;
    }
    h = (const CodePageHeader*)buf;
    if ((h->magic != 0x4C425043UL && h->magic != 0x38314247UL
         && h->magic != 0x39313243UL && h->magic != GMBXWC_CPB2_MAGIC)
        || h->code_page != s->code_page) {
        free(buf);
        return NULL;
    }
    if (h->magic == GMBXWC_CPB2_MAGIC && s->blob_size < sizeof(CodePageHeaderV2)) {
        free(buf);
        return NULL;
    }
    return buf;
}

/* Reads one table blob on first use, decodes it if packed, validates the
   plain blob and caches it; later contexts and one-shot calls share the
   cache. Returns NULL on any failure (only that index is affected). */
static const unsigned char* LoadTableBlob(unsigned long index) {
    TableSlot* s;
    unsigned char* buf;
    unsigned char* raw;
    const CodePageHeader* h;
    CodePageContext* tmp;
    const unsigned char* result;
    int locked;
    if (g_slots == NULL || index >= g_cp_count || !g_have_path) {
        return NULL;
    }
    s = &g_slots[index];
    locked = g_cs_ready; /* static-link edge: no DllMain, no lock */
    if (locked) {
        EnterCriticalSection(&g_cs);
    }
    result = NULL;
    if (s->blob != NULL) {
        result = s->blob;
    } else {
        buf = ReadBlobBytes(s);
        if (buf != NULL && ReadU32LE(buf) == GMBXWC_PACKED_MAGIC) {
            tmp = InitCodePageConverter(buf);
            if (tmp != NULL && tmp->is_valid && tmp->owned_blob != NULL) {
                raw = tmp->owned_blob;
                tmp->owned_blob = NULL; /* the cache owns it from here */
                free(buf);
                buf = raw;
            } else {
                free(buf);
                buf = NULL;
            }
            FreeCodePageConverter(tmp);
        }
        if (buf != NULL) {
            h = (const CodePageHeader*)buf;
            if ((h->magic != 0x4C425043UL && h->magic != 0x38314247UL
                 && h->magic != 0x39313243UL && h->magic != GMBXWC_CPB2_MAGIC)
                || h->code_page != s->code_page) {
                free(buf);
                buf = NULL;
            }
        }
        if (buf != NULL) {
            s->blob = buf;
            result = s->blob;
        }
    }
    if (locked) {
        LeaveCriticalSection(&g_cs);
    }
    return result;
}

/* Reads and decodes the NORM record on first use; later calls reuse it.
   Returns NULL when the bundle has no normalization data or it is bad. */
static const unsigned char* LoadNormBlob(void) {
    TableSlot* s;
    unsigned char* buf;
    unsigned char* raw;
    const unsigned char* result;
    int locked;
    if (g_slots == NULL || g_norm_slot >= g_table_count || !g_have_path) {
        return NULL;
    }
    s = &g_slots[g_norm_slot];
    locked = g_cs_ready;
    if (locked) {
        EnterCriticalSection(&g_cs);
    }
    result = NULL;
    if (s->blob != NULL) {
        result = s->blob;
    } else {
        buf = ReadSlotBytes(s);
        if (buf != NULL && ReadU32LE(buf) == GMBXWC_PACKED_MAGIC) {
            raw = GmbxwcUnpackBlob(buf);
            free(buf);
            buf = raw;
        }
        if (buf != NULL && ReadU32LE(buf) != 0x4D524F4EUL) { /* 'NORM' */
            free(buf);
            buf = NULL;
        }
        if (buf != NULL) {
            s->blob = buf;
            result = buf;
        }
    }
    if (locked) {
        LeaveCriticalSection(&g_cs);
    }
    return result;
}

GmbxwcNormalizer* CodePage_CreateNormalizer(void) {
    const unsigned char* blob;
    if (!EnsureBundleLoaded()) {
        return NULL;
    }
    blob = LoadNormBlob();
    if (blob == NULL) {
        return NULL;
    }
    return InitUnicodeNormalizer(blob);
}

/* Slot for a dense index; inventory only, never reads blob bytes. */
static TableSlot* BundleSlotByIndex(unsigned long index) {
    if (!EnsureBundleLoaded()) {
        return NULL;
    }
    if (g_slots == NULL || index >= g_cp_count) {
        return NULL;
    }
    return &g_slots[index];
}

/* Blob bytes for a dense index, or NULL (bad index / bundle unavailable). */
static const unsigned char* BundleBlobByIndex(unsigned long index) {
    if (!EnsureBundleLoaded()) {
        return NULL;
    }
    return LoadTableBlob(index);
}

unsigned long CodePage_EmbeddedCount(void) {
    if (!EnsureBundleLoaded()) {
        return 0;
    }
    return g_cp_count;
}

BOOL CodePage_EmbeddedInfo(unsigned long index, EmbeddedTableInfo* p_info) {
    TableSlot* s;
    if (p_info == NULL) {
        return FALSE;
    }
    s = BundleSlotByIndex(index);
    if (s == NULL) {
        return FALSE;
    }
    p_info->code_page = s->code_page;
    p_info->blob_name = s->blob_name;
    p_info->display_name = s->display_name;
    return TRUE;
}

BOOL CodePage_FindIndexForCodePage(unsigned long code_page, unsigned long* p_index) {
    unsigned long i;
    if (!EnsureBundleLoaded()) {
        return FALSE;
    }
    for (i = 0; i < g_cp_count; i++) {
        if (g_slots[i].code_page == code_page) {
            if (p_index) {
                *p_index = i;
            }
            return TRUE;
        }
    }
    return FALSE;
}

CodePageContext* CodePage_CreateConverter(unsigned long index) {
    const unsigned char* blob;
    CodePageContext* ctx;
    blob = BundleBlobByIndex(index);
    if (blob == NULL) {
        return NULL;
    }
    ctx = InitCodePageConverter(blob);
    if (ctx == NULL) {
        return NULL;
    }
    /* LoadTableBlob validated the blob before caching it; keep the guard. */
    if (ctx->code_page != g_slots[index].code_page) {
        FreeCodePageConverter(ctx);
        return NULL;
    }
    return ctx;
}

unsigned long CodePage_IndexedMB2WC(unsigned long index,
                      const unsigned char* src, unsigned long src_len,
                      wchar_t* dest, unsigned long dest_max, BOOL* lpbUnmapped) {
    CodePageContext* ctx;
    unsigned long result;
    ctx = CodePage_CreateConverter(index);
    if (ctx == NULL) {
        return 0;
    }
    result = CodePage_MB2WC(ctx, src, src_len, dest, dest_max, lpbUnmapped);
    FreeCodePageConverter(ctx);
    return result;
}

unsigned long CodePage_IndexedWC2MB(unsigned long index,
                      const wchar_t* src, unsigned long src_len,
                      unsigned char* dest, unsigned long dest_max, BOOL* lpbUnmapped) {
    CodePageContext* ctx;
    unsigned long result;
    ctx = CodePage_CreateConverter(index);
    if (ctx == NULL) {
        return 0;
    }
    result = CodePage_WC2MB(ctx, src, src_len, dest, dest_max, lpbUnmapped);
    FreeCodePageConverter(ctx);
    return result;
}
