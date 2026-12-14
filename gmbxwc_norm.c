/* gmbxwc_norm.c - Unicode NFC/NFD/NFKC/NFKD over UTF-16 (C89).
 *
 * Data comes from NORM.DAT (build_cpbl_norm.py, UnicodeData.txt +
 * CompositionExclusions.txt). The blob is 'CPLZ'-packed like the code page
 * tables; this module unpacks it through GmbxwcUnpackBlob().
 *
 * Layout (little-endian, see build_cpbl_norm.py):
 *   NormHeader (56 B): magic 'NORM', version, unicode_version, flags,
 *                      (offset, count) for canon, compat, pool, ccc, comp
 *   canon/compat: NormDecomp { u32 cp; u16 off; u8 len; u8 kind } (8 B)
 *   pool: u32 codepoints (fully expanded sequences)
 *   ccc:  NormCcc { u32 cp; u8 ccc; u8 pad[3] } (8 B)
 *   comp: NormPair { u32 starter; u32 combining; u32 composed } (12 B)
 *
 * Hangul syllables are algorithmic; decomposition sequences are stored fully
 * expanded, so runtime lookups never recurse.
 */
#include "gmbxwc_norm.h"
#include "gmbxwc_internal.h"

#define GMBXWC_NORM_MAGIC 0x4D524F4EUL /* 'NORM' */
#define GMBXWC_NORM_VERSION 1UL
#define GMBXWC_NORM_FLAG_CANON 1UL
#define GMBXWC_NORM_FLAG_COMPAT 2UL

typedef struct {
    unsigned long magic;
    unsigned long version;
    unsigned long unicode_version;
    unsigned long flags;
    unsigned long off_canon;
    unsigned long canon_count;
    unsigned long off_compat;
    unsigned long compat_count;
    unsigned long off_pool;
    unsigned long pool_count;
    unsigned long off_ccc;
    unsigned long ccc_count;
    unsigned long off_comp;
    unsigned long comp_count;
} NormHeader;

typedef struct {
    unsigned long cp;
    unsigned short off;
    unsigned char len;
    unsigned char kind;
} NormDecomp;

typedef struct {
    unsigned long cp;
    unsigned char ccc;
    unsigned char pad[3];
} NormCcc;

typedef struct {
    unsigned long starter;
    unsigned long combining;
    unsigned long composed;
} NormPair;

struct GmbxwcNormalizer {
    unsigned long magic;
    unsigned long version;
    unsigned long unicode_version;
    unsigned long flags;
    const NormDecomp* canon;
    unsigned long canon_count;
    const NormDecomp* compat;
    unsigned long compat_count;
    const unsigned long* pool;
    unsigned long pool_count;
    const NormCcc* ccc;
    unsigned long ccc_count;
    const NormPair* comp;
    unsigned long comp_count;
    unsigned char* owned_blob;
    int is_valid;
};

static unsigned long ReadU32LE(const unsigned char* p) {
    return ((unsigned long)p[0])
         | ((unsigned long)p[1] << 8)
         | ((unsigned long)p[2] << 16)
         | ((unsigned long)p[3] << 24);
}

static const NormDecomp* FindDecomp(const NormDecomp* table, unsigned long count,
                                    unsigned long cp) {
    unsigned long lo = 0;
    unsigned long hi = count;
    while (lo < hi) {
        unsigned long mid = lo + (hi - lo) / 2;
        if (table[mid].cp < cp) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo < count && table[lo].cp == cp) {
        return &table[lo];
    }
    return 0;
}

static const unsigned long* FindDecompSeq(const GmbxwcNormalizer* norm, unsigned long cp,
                                          int compat, unsigned long* p_len) {
    const NormDecomp* d = 0;
    if (compat) {
        d = FindDecomp(norm->compat, norm->compat_count, cp);
    }
    if (d == 0) {
        d = FindDecomp(norm->canon, norm->canon_count, cp);
    }
    if (d != 0) {
        *p_len = (unsigned long)d->len;
        return norm->pool + d->off;
    }
    return 0;
}

static unsigned char CccOf(const GmbxwcNormalizer* norm, unsigned long cp) {
    unsigned long lo = 0;
    unsigned long hi = norm->ccc_count;
    while (lo < hi) {
        unsigned long mid = lo + (hi - lo) / 2;
        if (norm->ccc[mid].cp < cp) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo < norm->ccc_count && norm->ccc[lo].cp == cp) {
        return norm->ccc[lo].ccc;
    }
    return 0;
}

static unsigned long ComposePair(const GmbxwcNormalizer* norm, unsigned long a,
                                 unsigned long b) {
    unsigned long lo;
    unsigned long hi;
    if (a >= 0x1100UL && a <= 0x1112UL && b >= 0x1161UL && b <= 0x1175UL) {
        return 0xAC00UL + ((a - 0x1100UL) * 21UL + (b - 0x1161UL)) * 28UL;
    }
    if (a >= 0xAC00UL && a <= 0xD7A3UL && b >= 0x11A8UL && b <= 0x11C2UL) {
        if ((a - 0xAC00UL) % 28UL == 0) {
            return a + (b - 0x11A7UL);
        }
    }
    lo = 0;
    hi = norm->comp_count;
    while (lo < hi) {
        unsigned long mid = lo + (hi - lo) / 2;
        if (norm->comp[mid].starter < a
            || (norm->comp[mid].starter == a && norm->comp[mid].combining < b)) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo < norm->comp_count && norm->comp[lo].starter == a
        && norm->comp[lo].combining == b) {
        return norm->comp[lo].composed;
    }
    return 0;
}

static unsigned long NextCp(const wchar_t* src, unsigned long len, unsigned long* pos) {
    unsigned long wc = (unsigned long)src[*pos];
    (*pos)++;
    if (wc >= 0xD800UL && wc <= 0xDBFFUL && *pos < len) {
        unsigned long low = (unsigned long)src[*pos];
        if (low >= 0xDC00UL && low <= 0xDFFFUL) {
            (*pos)++;
            return 0x10000UL + ((wc - 0xD800UL) << 10) + (low - 0xDC00UL);
        }
    }
    return wc;
}

static int IsHangul(unsigned long cp) {
    return cp >= 0xAC00UL && cp <= 0xD7A3UL;
}

static unsigned long HangulDecomp(unsigned long cp, unsigned long out[3]) {
    unsigned long s = cp - 0xAC00UL;
    out[0] = 0x1100UL + s / 588UL;
    out[1] = 0x1161UL + (s % 588UL) / 28UL;
    if (s % 28UL) {
        out[2] = 0x11A7UL + s % 28UL;
        return 3;
    }
    return 2;
}

static unsigned long DecomposedCount(const GmbxwcNormalizer* norm, const wchar_t* src,
                                     unsigned long src_len, int compat) {
    unsigned long pos = 0;
    unsigned long count = 0;
    while (pos < src_len) {
        unsigned long cp = NextCp(src, src_len, &pos);
        unsigned long len = 0;
        if (IsHangul(cp)) {
            count += ((cp - 0xAC00UL) % 28UL) ? 3UL : 2UL;
        } else if (FindDecompSeq(norm, cp, compat, &len) != 0) {
            count += len;
        } else {
            count += 1;
        }
    }
    return count;
}

static void FillDecomposed(const GmbxwcNormalizer* norm, const wchar_t* src,
                           unsigned long src_len, int compat, unsigned long* out) {
    unsigned long pos = 0;
    unsigned long w = 0;
    while (pos < src_len) {
        unsigned long cp = NextCp(src, src_len, &pos);
        if (IsHangul(cp)) {
            unsigned long seq[3];
            unsigned long n = HangulDecomp(cp, seq);
            unsigned long i;
            for (i = 0; i < n; i++) {
                out[w++] = seq[i];
            }
        } else {
            unsigned long len = 0;
            const unsigned long* seq = FindDecompSeq(norm, cp, compat, &len);
            if (seq != 0) {
                unsigned long i;
                for (i = 0; i < len; i++) {
                    out[w++] = seq[i];
                }
            } else {
                out[w++] = cp;
            }
        }
    }
}

static void CanonicalOrder(const GmbxwcNormalizer* norm, unsigned long* buf,
                           unsigned long count) {
    unsigned long i;
    for (i = 1; i < count; i++) {
        unsigned long cp = buf[i];
        unsigned char cc = CccOf(norm, cp);
        unsigned long j;
        if (cc == 0) {
            continue;
        }
        j = i;
        while (j > 0) {
            unsigned char prev = CccOf(norm, buf[j - 1]);
            if (prev <= cc) {
                break;
            }
            buf[j] = buf[j - 1];
            j--;
        }
        buf[j] = cp;
    }
}

static unsigned long ComposeBuffer(const GmbxwcNormalizer* norm, unsigned long* buf,
                                   unsigned long count) {
    unsigned long out_len;
    unsigned long i;
    unsigned long starter = 0;
    int have_starter;
    unsigned char last_cc;

    if (count == 0) {
        return 0;
    }
    out_len = 1;
    have_starter = (CccOf(norm, buf[0]) == 0);
    last_cc = CccOf(norm, buf[0]);
    for (i = 1; i < count; i++) {
        unsigned long cp = buf[i];
        unsigned char cc = CccOf(norm, cp);
        if (have_starter && (last_cc < cc || last_cc == 0)) {
            unsigned long composed = ComposePair(norm, buf[starter], cp);
            if (composed != 0) {
                buf[starter] = composed;
                continue;
            }
        }
        if (cc == 0) {
            starter = out_len;
            have_starter = 1;
        }
        last_cc = cc;
        buf[out_len++] = cp;
    }
    return out_len;
}

GmbxwcNormalizer* InitUnicodeNormalizer(const unsigned char* blob) {
    const NormHeader* h;
    GmbxwcNormalizer* norm;
    unsigned char* owned = 0;
    const unsigned char* data = blob;

    if (blob == NULL) {
        return NULL;
    }
    if (ReadU32LE(blob) == GMBXWC_PACKED_MAGIC) {
        owned = GmbxwcUnpackBlob(blob);
        if (owned == NULL) {
            return NULL;
        }
        data = owned;
    }
    h = (const NormHeader*)data;
    if (h->magic != GMBXWC_NORM_MAGIC || h->version != GMBXWC_NORM_VERSION
        || (h->flags & GMBXWC_NORM_FLAG_CANON) == 0) {
        free(owned);
        return NULL;
    }
    norm = (GmbxwcNormalizer*)malloc(sizeof(GmbxwcNormalizer));
    if (norm == NULL) {
        free(owned);
        return NULL;
    }
    norm->magic = h->magic;
    norm->version = h->version;
    norm->unicode_version = h->unicode_version;
    norm->flags = h->flags;
    norm->canon = (const NormDecomp*)(data + h->off_canon);
    norm->canon_count = h->canon_count;
    norm->compat = (const NormDecomp*)(data + h->off_compat);
    norm->compat_count = h->compat_count;
    norm->pool = (const unsigned long*)(data + h->off_pool);
    norm->pool_count = h->pool_count;
    norm->ccc = (const NormCcc*)(data + h->off_ccc);
    norm->ccc_count = h->ccc_count;
    norm->comp = (const NormPair*)(data + h->off_comp);
    norm->comp_count = h->comp_count;
    norm->owned_blob = owned;
    norm->is_valid = 1;
    return norm;
}

void FreeUnicodeNormalizer(GmbxwcNormalizer* norm) {
    if (norm == NULL) {
        return;
    }
    if (norm->owned_blob != NULL) {
        free(norm->owned_blob);
    }
    free(norm);
}

unsigned long NormalizeUTF16(const GmbxwcNormalizer* norm,
                             const wchar_t* src, unsigned long src_len,
                             unsigned long form,
                             wchar_t* dest, unsigned long dest_max) {
    unsigned long* buf;
    unsigned long count;
    unsigned long pos;
    unsigned long written;
    int compat;
    int compose;

    if (norm == NULL || !norm->is_valid || src == NULL) {
        return 0;
    }
    switch (form) {
        case GMBXWC_NFC:
        case GMBXWC_NFD:
        case GMBXWC_NFKC:
        case GMBXWC_NFKD:
            break;
        default:
            return 0;
    }
    compat = (form == GMBXWC_NFKC || form == GMBXWC_NFKD);
    compose = (form == GMBXWC_NFC || form == GMBXWC_NFKC);

    count = DecomposedCount(norm, src, src_len, compat);
    if (count == 0) {
        return 0;
    }
    buf = (unsigned long*)malloc(count * sizeof(unsigned long));
    if (buf == NULL) {
        return 0;
    }
    FillDecomposed(norm, src, src_len, compat, buf);
    CanonicalOrder(norm, buf, count);
    if (compose) {
        count = ComposeBuffer(norm, buf, count);
    }

    pos = 0;
    written = 0;
    while (pos < count) {
        unsigned long cp = buf[pos++];
        if (cp > 0xFFFFUL) {
            if (dest != NULL) {
                if (written + 2 > dest_max) {
                    break;
                }
                cp -= 0x10000UL;
                dest[written++] = (wchar_t)(0xD800UL + (cp >> 10));
                dest[written++] = (wchar_t)(0xDC00UL + (cp & 0x3FFUL));
            } else {
                written += 2;
            }
        } else {
            if (dest != NULL) {
                if (written + 1 > dest_max) {
                    break;
                }
                dest[written++] = (wchar_t)cp;
            } else {
                written += 1;
            }
        }
    }
    free(buf);
    return written;
}
