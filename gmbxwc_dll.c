/* gmbxwc_dll.c - gmbxwc.dll resource glue (C89).
 *
 * Embeds all 20 CPBL tables as Windows resources (see gmbxwc.rc) and
 * exposes them through a dense 0-based index API declared in gmbxwc.h.
 * The engine itself stays in gmbxwc.c; this file only resolves blobs
 * from resources and forwards to InitCodePageConverter / CodePage_MB2WC /
 * CodePage_WC2MB.
 *
 * Resource blobs live as long as the DLL is loaded and are usually packed
 * ('CPLZ'). The first use of an index decodes the blob into a shared cache;
 * every later ctx (and one-shot call) uses that decoded copy. Free every ctx
 * with FreeCodePageConverter BEFORE unloading the DLL.
 */
#include "gmbxwc.h"
#include "gmbxwc_norm.h"
#include "gmbxwc_internal.h"

static HINSTANCE g_hGmbxwcInstance = NULL;
static CRITICAL_SECTION g_cs;
static int g_cs_ready = 0;

#define GMBXWC_RES_BASE 1000
#define GMBXWC_NORM_RES_ID 2000

static unsigned long ReadU32LE(const unsigned char* p) {
    return ((unsigned long)p[0])
         | ((unsigned long)p[1] << 8)
         | ((unsigned long)p[2] << 16)
         | ((unsigned long)p[3] << 24);
}

/* Inventory entry: dense index is the position in this table. */
typedef struct {
    unsigned long code_page;
    const char* blob_name;
    const char* display_name;
} TableEntry;

static const TableEntry g_tables[] = {
    { 932,   "CP932.DAT",   "Shift-JIS (CP932)" },
    { 936,   "CP936.DAT",   "GBK (CP936)" },
    { 949,   "CP949.DAT",   "EUC-KR (CP949)" },
    { 950,   "CP950.DAT",   "Big5 UAO 2.50 (CP950)" },
    { 951,   "HKSCS2K8.DAT","Big5-HKSCS-2008 (CP951)" },
    { 54936, "GB18030.DAT", "GB18030 (CP54936)" },
    { 21937, "IBM937.DAT",  "IBM EBCDIC Trad-Chinese Host (CP21937)" },
    { 21939, "IBM939.DAT",  "IBM EBCDIC Japanese Latin-Kanji (CP21939)" },
    { 21930, "IBM930.DAT",  "IBM EBCDIC Japanese Katakana-Kanji (CP21930)" },
    { 21933, "IBM933.DAT",  "IBM EBCDIC Korean (CP21933)" },
    { 21935, "IBM935.DAT",  "IBM EBCDIC Simp-Chinese Host (CP21935)" },
    { 21932, "EUCJP.DAT",   "EUC-JP (CP21932)" },
    { 21950, "EUCTW.DAT",   "EUC-TW (CP21950)" },
    { 20000, "c_20000.dat", "Chinese Traditional EUC-TW/CNS-MS (CP20000)" },
    { 20001, "c_20001.dat", "Chinese Traditional TCA (CP20001)" },
    { 20002, "c_20002.dat", "Chinese Traditional ETen (CP20002)" },
    { 20003, "c_20003.dat", "Chinese Traditional IBM5550 (CP20003)" },
    { 20004, "c_20004.dat", "Chinese Traditional Teletext (CP20004)" },
    { 20005, "c_20005.dat", "Chinese Traditional Wang (CP20005)" },
    { 20932, "c_20932.dat", "ENC-JP-MS (CP20932)" }
};

#define GMBXWC_TABLE_N (sizeof(g_tables) / sizeof(g_tables[0]))

/* Decoded packed tables, shared by every context and one-shot call.
   Filled lazily (one decode per index) and released at unload. */
static unsigned char* g_decoded[GMBXWC_TABLE_N];

/* Decoded NORM resource (optional feature), released at unload. */
static unsigned char* g_norm_decoded = NULL;

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    unsigned long i;
    (void)lpvReserved;
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_hGmbxwcInstance = hinstDLL;
        InitializeCriticalSection(&g_cs);
        g_cs_ready = 1;
        /*DisableThreadLibraryCalls(hinstDLL);*/
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        for (i = 0; i < (unsigned long)GMBXWC_TABLE_N; i++) {
            if (g_decoded[i] != NULL) {
                free(g_decoded[i]);
                g_decoded[i] = NULL;
            }
        }
        if (g_norm_decoded != NULL) {
            free(g_norm_decoded);
            g_norm_decoded = NULL;
        }
        if (g_cs_ready) {
            DeleteCriticalSection(&g_cs);
            g_cs_ready = 0;
        }
    }
    return TRUE;
}

/* Resolve the locked resource bytes for a dense index. Returns NULL on error. */
static const unsigned char* LockedBlobByIndex(unsigned long index, unsigned long* p_size) {
    HRSRC hrsrc;
    HGLOBAL hglob;
    DWORD size;
    const unsigned char* ptr;
    const CodePageHeader* h;

    if (p_size) {
        *p_size = 0;
    }
    if (index >= GMBXWC_TABLE_N) {
        return NULL;
    }
    if (g_hGmbxwcInstance == NULL) {
        return NULL;
    }
    hrsrc = FindResourceA(g_hGmbxwcInstance,
                          MAKEINTRESOURCEA(GMBXWC_RES_BASE + index),
                          "CPBL");
    if (hrsrc == NULL) {
        return NULL;
    }
    size = SizeofResource(g_hGmbxwcInstance, hrsrc);
    if (size < (DWORD)sizeof(CodePageHeader)) {
        return NULL;
    }
    hglob = LoadResource(g_hGmbxwcInstance, hrsrc);
    if (hglob == NULL) {
        return NULL;
    }
    ptr = (const unsigned char*)LockResource(hglob);
    if (ptr == NULL) {
        return NULL;
    }
    /* Packed table: the header is compressed, so only the container can be
       checked here; the decoded codepage is verified by CreateConverter. */
    if (ReadU32LE(ptr) == GMBXWC_PACKED_MAGIC) {
        unsigned long raw_size = ReadU32LE(ptr + 4);
        unsigned long payload_size = ReadU32LE(ptr + 8);
        unsigned long stride = ReadU32LE(ptr + 12);
        if (size < GMBXWC_PACKED_HDR_SIZE
            || raw_size < (unsigned long)sizeof(CodePageHeader)
            || payload_size == 0
            || payload_size > (unsigned long)size - GMBXWC_PACKED_HDR_SIZE
            || stride < 1 || stride > 8) {
            return NULL;
        }
        if (p_size) {
            *p_size = (unsigned long)size;
        }
        return ptr;
    }
    /* Light validation: known magic + expected codepage. No copy; no unlock/free needed. */
    h = (const CodePageHeader*)ptr;
    if (h->magic != 0x4C425043UL && h->magic != 0x38314247UL
        && h->magic != 0x39313243UL && h->magic != GMBXWC_CPB2_MAGIC) {
        return NULL;
    }
    if (h->magic == GMBXWC_CPB2_MAGIC && size < (DWORD)sizeof(CodePageHeaderV2)) {
        return NULL;
    }
    if (h->code_page != g_tables[index].code_page) {
        return NULL;
    }
    if (p_size) {
        *p_size = (unsigned long)size;
    }
    return ptr;
}

/* Resource bytes for a dense index. Packed tables are decoded once and cached
   in g_decoded[] so contexts and one-shot calls share one decoded copy.
   Returns NULL if the blob is unavailable or fails validation. */
static const unsigned char* SharedBlobByIndex(unsigned long index) {
    const unsigned char* blob;
    CodePageContext* tmp;
    unsigned char* decoded;

    blob = LockedBlobByIndex(index, NULL);
    if (blob == NULL) {
        return NULL;
    }
    if (ReadU32LE(blob) != GMBXWC_PACKED_MAGIC) {
        return blob; /* plain resource: zero-copy */
    }
    if (g_cs_ready) {
        EnterCriticalSection(&g_cs);
    }
    decoded = g_decoded[index];
    if (decoded == NULL) {
        tmp = InitCodePageConverter(blob);
        if (tmp != NULL && tmp->is_valid && tmp->owned_blob != NULL
            && tmp->code_page == g_tables[index].code_page) {
            decoded = tmp->owned_blob;
            tmp->owned_blob = NULL; /* the cache owns it from here */
            g_decoded[index] = decoded;
        }
        FreeCodePageConverter(tmp);
    }
    if (g_cs_ready) {
        LeaveCriticalSection(&g_cs);
    }
    return decoded;
}

/* Locked 'NORM' resource bytes (packed, or a plain blob). */
static const unsigned char* LockedNormBlob(unsigned long* p_size) {
    HRSRC hrsrc;
    HGLOBAL hglob;
    DWORD size;
    const unsigned char* ptr;

    if (p_size) {
        *p_size = 0;
    }
    if (g_hGmbxwcInstance == NULL) {
        return NULL;
    }
    hrsrc = FindResourceA(g_hGmbxwcInstance, MAKEINTRESOURCEA(GMBXWC_NORM_RES_ID), "NORM");
    if (hrsrc == NULL) {
        return NULL;
    }
    size = SizeofResource(g_hGmbxwcInstance, hrsrc);
    if (size < GMBXWC_PACKED_HDR_SIZE) {
        return NULL;
    }
    hglob = LoadResource(g_hGmbxwcInstance, hrsrc);
    if (hglob == NULL) {
        return NULL;
    }
    ptr = (const unsigned char*)LockResource(hglob);
    if (ptr == NULL) {
        return NULL;
    }
    if (p_size) {
        *p_size = (unsigned long)size;
    }
    return ptr;
}

/* Plain NORM bytes, decoded once from the resource and shared by contexts. */
static const unsigned char* SharedNormBlob(void) {
    const unsigned char* blob;
    const unsigned char* result;

    blob = LockedNormBlob(NULL);
    if (blob == NULL) {
        return NULL;
    }
    if (ReadU32LE(blob) != GMBXWC_PACKED_MAGIC) {
        return blob;
    }
    if (g_cs_ready) {
        EnterCriticalSection(&g_cs);
    }
    if (g_norm_decoded == NULL) {
        g_norm_decoded = GmbxwcUnpackBlob(blob);
    }
    result = g_norm_decoded;
    if (g_cs_ready) {
        LeaveCriticalSection(&g_cs);
    }
    return result;
}

GmbxwcNormalizer* CodePage_CreateNormalizer(void) {
    const unsigned char* blob = SharedNormBlob();
    if (blob == NULL) {
        return NULL;
    }
    return InitUnicodeNormalizer(blob);
}

unsigned long CodePage_EmbeddedCount(void) {
    return (unsigned long)GMBXWC_TABLE_N;
}

BOOL CodePage_EmbeddedInfo(unsigned long index, EmbeddedTableInfo* p_info) {
    if (p_info == NULL) {
        return FALSE;
    }
    if (index >= GMBXWC_TABLE_N) {
        return FALSE;
    }
    p_info->code_page = g_tables[index].code_page;
    p_info->blob_name = g_tables[index].blob_name;
    p_info->display_name = g_tables[index].display_name;
    return TRUE;
}

BOOL CodePage_FindIndexForCodePage(unsigned long code_page, unsigned long* p_index) {
    unsigned long i;
    for (i = 0; i < (unsigned long)GMBXWC_TABLE_N; i++) {
        if (g_tables[i].code_page == code_page) {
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
    blob = SharedBlobByIndex(index);
    if (blob == NULL) {
        return NULL;
    }
    ctx = InitCodePageConverter(blob);
    if (ctx == NULL) {
        return NULL;
    }
    /* The cache is validated on fill; keep the guard for plain resources. */
    if (ctx->code_page != g_tables[index].code_page) {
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
