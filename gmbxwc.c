#include "gmbxwc.h"
#include "gmbxwc_internal.h"
#include "third_party/lz0/lz0dec_min.h"

/* GB18030 4-byte algorithmic base: bytes 90 30 81 30 (linear index 189000)
   encode U+10000; every supplementary-plane codepoint maps as
   index = codepoint - 0x10000 + GB18030_SUPP_INDEX_BASE. */
#define GB18030_SUPP_INDEX_BASE 189000UL

static unsigned long ReadU32LE(const unsigned char* p) {
    return ((unsigned long)p[0])
         | ((unsigned long)p[1] << 8)
         | ((unsigned long)p[2] << 16)
         | ((unsigned long)p[3] << 24);
}

/* Decodes a 'CPLZ' container into a malloc'd raw blob (NULL on any failure).
   Layout: 'CPLZ', raw_size, payload_size, stride, LZ0 v0.1 payload.
   The payload is the blob with its bytes de-interleaved by `stride`; this
   restores the original byte order. */
unsigned char* GmbxwcUnpackBlob(const unsigned char* blob) {
    unsigned long raw_size;
    unsigned long payload_size;
    unsigned long stride;
    unsigned char* scratch;
    unsigned char* out;
    unsigned long k;
    unsigned long off;
    unsigned long p;
    unsigned long chunk;

    raw_size = ReadU32LE(blob + 4);
    payload_size = ReadU32LE(blob + 8);
    stride = ReadU32LE(blob + 12);
    if (raw_size < sizeof(CodePageHeader) || payload_size == 0
        || stride < 1 || stride > 8) {
        return NULL;
    }
    out = (unsigned char*)malloc(raw_size);
    if (out == NULL) {
        return NULL;
    }
    if (stride == 1) {
        if (lz0dec_min_ex(blob + GMBXWC_PACKED_HDR_SIZE, payload_size,
                          out, raw_size) != (int64_t)raw_size) {
            free(out);
            return NULL;
        }
        return out;
    }
    scratch = (unsigned char*)malloc(raw_size);
    if (scratch == NULL) {
        free(out);
        return NULL;
    }
    if (lz0dec_min_ex(blob + GMBXWC_PACKED_HDR_SIZE, payload_size,
                      scratch, raw_size) != (int64_t)raw_size) {
        free(scratch);
        free(out);
        return NULL;
    }
    off = 0;
    for (k = 0; k < stride && k < raw_size; k++) {
        chunk = (raw_size - k + stride - 1) / stride;
        for (p = 0; p < chunk; p++) {
            out[k + p * stride] = scratch[off + p];
        }
        off += chunk;
    }
    free(scratch);
    return out;
}

CodePageContext* InitCodePageConverter(const unsigned char* blob_data) {
    const CodePageHeader* h;
    CodePageContext* ctx;
    unsigned char* owned = NULL;

    if (blob_data == NULL) {
        return NULL;
    }
    if (ReadU32LE(blob_data) == GMBXWC_PACKED_MAGIC) {
        owned = GmbxwcUnpackBlob(blob_data);
        if (owned == NULL) {
            return NULL;
        }
        blob_data = owned;
    }
    h = (const CodePageHeader*)blob_data;
    ctx = (CodePageContext*)malloc(sizeof(CodePageContext));
    if (ctx == NULL) {
        free(owned);
        return NULL;
    }
    ctx->owned_blob = owned;

    ctx->is_valid = 0;
    ctx->magic = h->magic;
    ctx->code_page = h->code_page;
    ctx->is_stateful_ebcdic = 0;
    ctx->is_gb18030 = 0;
    ctx->is_32bit_pool = h->is_32bit_pool;
    
    ctx->trail_windows = (const ResourceTrailWindow*)(blob_data + h->off_windows);
    ctx->pool16 = (const unsigned short*)(blob_data + h->off_pool);
    ctx->pool32 = (const unsigned long*)(blob_data + h->off_pool);
    ctx->wchar_directory = (const unsigned short*)(blob_data + h->off_dir);
    ctx->def_char = h->def_char; /* NEW: Code Page specified default char for unmapped */
    ctx->wchar_page_pool = (const unsigned short*)(blob_data + h->off_pages);
    
    ctx->ext_b_table = 0;
    ctx->ext_b_count = 0;
    ctx->gb_ranges = 0;
    ctx->gb_range_count = 0;
    ctx->dbcs_lead_table = 0;
    ctx->sbcs_table = 0;
    ctx->dbcs_first_byte_table = 0;
    ctx->expansions = 0;
    ctx->expansion_count = 0;

    /* Route 1: GB18030 Engine Configuration */
    if (h->magic == 0x38314247) { /* 'GB18' */
        ctx->is_gb18030 = 1;
        ctx->sbcs_table = (const unsigned short*)(blob_data + sizeof(CodePageHeader));
        ctx->dbcs_lead_table = (const unsigned short*)(blob_data + sizeof(CodePageHeader) + 512);
        ctx->gb_ranges = (const GB18030Range*)(blob_data + h->off_extra);
        ctx->gb_range_count = h->extra_count;
        ctx->is_valid = 1;
    }
    /* Route 2: Stateful EBCDIC Configuration */
    else if (h->magic == 0x39313243) { /* 'C219' */
        ctx->is_stateful_ebcdic = 1;
        ctx->sbcs_table = (const unsigned short*)(blob_data + sizeof(CodePageHeader));
        ctx->dbcs_first_byte_table = (const unsigned short*)(blob_data + sizeof(CodePageHeader) + 512);
        ctx->is_valid = 1;
    }
    /* Route 3: Standard Stateless DBCS Configuration ('CPBL' or 'CPB2') */
    else if (h->magic == 0x4C425043 || h->magic == GMBXWC_CPB2_MAGIC) {
        unsigned long header_size = sizeof(CodePageHeader);
        if (h->magic == GMBXWC_CPB2_MAGIC) {
            const CodePageHeaderV2* h2 = (const CodePageHeaderV2*)blob_data;
            header_size = sizeof(CodePageHeaderV2);
            if (h2->expansion_count != 0 && h2->off_expansions >= header_size) {
                ctx->expansions = (const CodePageExpansion*)(blob_data + h2->off_expansions);
                ctx->expansion_count = h2->expansion_count;
            }
        }
        ctx->sbcs_table = (const unsigned short*)(blob_data + header_size);
        ctx->dbcs_lead_table = (const unsigned short*)(blob_data + header_size + 512);
        if (h->off_extra != 0) {
            ctx->ext_b_table = (const ExtBMapping*)(blob_data + h->off_extra);
            ctx->ext_b_count = h->extra_count;
        }
        ctx->is_valid = 1;
    }

    return ctx;
}

void FreeCodePageConverter(CodePageContext* ctx) {
    if (ctx == NULL) {
        return;
    }
    if (ctx->owned_blob != NULL) {
        free(ctx->owned_blob);
    }
    free(ctx);
}

/* ========================================================================= */
/* MULTIBYTE -> WIDECHAR UNIFIED IMPLEMENTATION                              */
/* ========================================================================= */
unsigned long CodePage_MB2WC(const CodePageContext* ctx, const unsigned char* src, unsigned long src_len, wchar_t* dest, unsigned long dest_max, BOOL* lpbUnmapped) {
    const unsigned char* src_end;
    unsigned long written = 0;
    int ebcdic_mode = EBCDIC_MODE_SBCS;

    if (!ctx || !ctx->is_valid || !src) return 0;
    src_end = src + src_len;

    while (src < src_end) {
        unsigned char b1 = *src++;
        unsigned long cp_val = 0;
        int expansion_hit = 0;
        unsigned short exp_cp1 = 0;
        unsigned short exp_cp2 = 0;

        /* GB18030 Stream Processing Path */
        if (ctx->is_gb18030) {
            unsigned short lead_info = ctx->dbcs_lead_table[b1];
            if ((lead_info & 0x8000) == 0) {
                cp_val = ctx->sbcs_table[b1]; /* 1-Byte SBCS Match */
                if (cp_val == 0 || cp_val == 0xFFFD) {
                    cp_val = (b1 == 0) ? 0 : 0xFFFD;
                    if (lpbUnmapped) *lpbUnmapped = TRUE;
                }
            } else {
                if (src >= src_end) {
                    if (lpbUnmapped) *lpbUnmapped = TRUE;
                    break;
                }
                {
                    unsigned char b2 = *src;
                    /* Check if the second byte marks an algorithmic 4-byte boundary */
                    if (b2 >= 0x30 && b2 <= 0x39) {
                        src++; /* Safe to consume b2 */
                        if (src + 2 > src_end) {
                            if (lpbUnmapped) *lpbUnmapped = TRUE;
                            break;
                        }
                        {
                            unsigned char b3 = *src++;
                            unsigned char b4 = *src++;
                            unsigned long idx = (b1 - 0x81) * 12600UL + (b2 - 0x30) * 1260UL + (b3 - 0x81) * 10UL + (b4 - 0x30);
                            long left = 0;
                            long right = (long)ctx->gb_range_count - 1;
                            int range_found = 0;
                            unsigned long supp_cp = 0;

                            cp_val = 0xFFFD;
                            while (left <= right) {
                                long mid = left + (right - left) / 2;
                                const GB18030Range* r = &ctx->gb_ranges[mid];
                                if (idx >= r->start_index && idx <= r->end_index) {
                                    cp_val = r->start_unicode + (idx - r->start_index);
                                    range_found = 1;
                                    break;
                                }
                                if (r->start_index < idx) left = mid + 1;
                                else right = mid - 1;
                            }
                            if (!range_found && idx >= GB18030_SUPP_INDEX_BASE) {
                                /* Algorithmic supplementary-plane mapping */
                                supp_cp = idx - GB18030_SUPP_INDEX_BASE + 0x10000UL;
                                if (supp_cp <= 0x10FFFFUL) {
                                    cp_val = supp_cp;
                                    range_found = 1;
                                }
                            }
                            if (!range_found) {
                                if (lpbUnmapped) *lpbUnmapped = TRUE;
                            }
                        }
                    } else {
                        /* Normal 2-Byte Range execution pass */
                        unsigned char b2_real = *src++;
                        unsigned short w_idx = lead_info & 0x7FFF;
                        ResourceTrailWindow w = ctx->trail_windows[w_idx];
                        if (b2_real >= w.min_trail && b2_real <= w.max_trail) {
                            cp_val = ctx->pool16[w.pool_offset + (b2_real - w.min_trail)];
                            if (cp_val == 0 || cp_val == 0xFFFD) {
                                cp_val = 0xFFFD;
                                if (lpbUnmapped) *lpbUnmapped = TRUE;
                            }
                        } else {
                            cp_val = 0xFFFD;
                            if (lpbUnmapped) *lpbUnmapped = TRUE;
                        }
                    }
                }
            }
        }
        /* Path A: Stateful EBCDIC Logic */
        else if (ctx->is_stateful_ebcdic) {
            if (b1 == 0x0E) { ebcdic_mode = EBCDIC_MODE_DBCS; continue; }
            if (b1 == 0x0F) { ebcdic_mode = EBCDIC_MODE_SBCS; continue; }

            if (ebcdic_mode == EBCDIC_MODE_SBCS) {
                cp_val = ctx->sbcs_table[b1];
                if (cp_val == 0 || cp_val == 0xFFFD) {
                    cp_val = 0xFFFD;
                    if (lpbUnmapped) *lpbUnmapped = TRUE;
                }
            } else {
                if (src >= src_end) {
                    if (lpbUnmapped) *lpbUnmapped = TRUE;
                    break;
                }
                {
                    unsigned char b2 = *src++;
                    unsigned short w_idx = ctx->dbcs_first_byte_table[b1];
                    if (w_idx != 0xFFFF) {
                        ResourceTrailWindow w = ctx->trail_windows[w_idx];
                        if (b2 >= w.min_trail && b2 <= w.max_trail) {
                            cp_val = ctx->pool16[w.pool_offset + (b2 - w.min_trail)];
                            if (cp_val == 0 || cp_val == 0xFFFD) {
                                cp_val = 0xFFFD;
                                if (lpbUnmapped) *lpbUnmapped = TRUE;
                            }
                        } else {
                            cp_val = 0xFFFD;
                            if (lpbUnmapped) *lpbUnmapped = TRUE;
                        }
                    } else {
                        cp_val = 0xFFFD;
                        if (lpbUnmapped) *lpbUnmapped = TRUE;
                    }
                }
            }
        } 
        /* Path B: Stateless Multi-Byte Logic (Big5, Shift-JIS, EUC-JP, EUC-TW, etc) */
        else {
            unsigned short lead_info = ctx->dbcs_lead_table[b1];

            /* Single-byte character (ASCII, Half-width Katakana, etc.) */
            if ((lead_info & 0x8000) == 0) {
                cp_val = ctx->sbcs_table[b1];
                if (cp_val == 0 || cp_val == 0xFFFD) {
                    cp_val = (b1 == 0) ? 0 : 0xFFFD;
                    if (lpbUnmapped) *lpbUnmapped = TRUE;
                }
            } 
            /* Multi-byte sequence lead byte */
            else {
                unsigned short w_idx = lead_info & 0x7FFF;
                ResourceTrailWindow w = ctx->trail_windows[w_idx];

                /* Intermediate Node Traversal (3-byte / 4-byte sequences) */
                while (w.action_type == 2) {
                    if (src >= src_end) {
                        cp_val = 0xFFFD;
                        if (lpbUnmapped) *lpbUnmapped = TRUE;
                        break;
                    }
                    {
                        unsigned char b_next = *src++;
                        if (b_next >= w.min_trail && b_next <= w.max_trail) {
                            w_idx = (unsigned short)(w.pool_offset + (b_next - w.min_trail));
                            w = ctx->trail_windows[w_idx];
                        } else {
                            cp_val = 0xFFFD;
                            if (lpbUnmapped) *lpbUnmapped = TRUE;
                            break;
                        }
                    }
                }

                /* Final Trail Byte Evaluation */
                if (cp_val != 0xFFFD) {
                    if (src >= src_end) {
                        cp_val = 0xFFFD;
                        if (lpbUnmapped) *lpbUnmapped = TRUE;
                    } else {
                        unsigned char b2_real = *src++;
                        if (ctx->expansion_count != 0) {
                            unsigned short key = (unsigned short)(((unsigned short)b1 << 8) | b2_real);
                            unsigned long ei;
                            for (ei = 0; ei < ctx->expansion_count; ei++) {
                                if (ctx->expansions[ei].mb_val == key) {
                                    exp_cp1 = ctx->expansions[ei].cp1;
                                    exp_cp2 = ctx->expansions[ei].cp2;
                                    expansion_hit = 1;
                                    break;
                                }
                            }
                        }
                        if (!expansion_hit) {
                            if (b2_real >= w.min_trail && b2_real <= w.max_trail) {
                                if (ctx->is_32bit_pool) {
                                    cp_val = ctx->pool32[w.pool_offset + (b2_real - w.min_trail)];
                                } else {
                                    cp_val = ctx->pool16[w.pool_offset + (b2_real - w.min_trail)];
                                }

                                if (cp_val == 0 || cp_val == 0xFFFD) {
                                    cp_val = 0xFFFD;
                                    if (lpbUnmapped) *lpbUnmapped = TRUE;
                                }
                            } else {
                                cp_val = 0xFFFD;
                                if (lpbUnmapped) *lpbUnmapped = TRUE;
                            }
                        }
                    }
                }
            }
        }

        /* Write value to destination buffer */
        if (expansion_hit) {
            if (dest) {
                if (written + 2 > dest_max) break;
                dest[written++] = (wchar_t)exp_cp1;
                dest[written++] = (wchar_t)exp_cp2;
            } else { written += 2; }
        } else if (cp_val > 0xFFFF) {
            if (dest) {
                if (written + 2 > dest_max) break;
                cp_val -= 0x10000;
                dest[written++] = (wchar_t)(0xD800 + (cp_val >> 10));
                dest[written++] = (wchar_t)(0xDC00 + (cp_val & 0x3FF));
            } else { written += 2; }
        } else {
            if (dest) {
                if (written + 1 > dest_max) break;
                dest[written++] = (wchar_t)cp_val;
            } else { written += 1; }
        }
    }
    return written;
}

/* ========================================================================= */
/* WIDECHAR -> MULTIBYTE UNIFIED IMPLEMENTATION                              */
/* ========================================================================= */
unsigned long CodePage_WC2MB(const CodePageContext* ctx, const wchar_t* src, unsigned long src_len, unsigned char* dest, unsigned long dest_max, BOOL* lpbUnmapped) {
    const wchar_t* src_end;
    unsigned long written = 0;
    int ebcdic_mode = EBCDIC_MODE_SBCS;

    if (!ctx || !ctx->is_valid || !src) return 0;
    src_end = src + src_len;

    while (src < src_end) {
        wchar_t wc = *src++;
        unsigned long cp_val = 0;
        int expansion_hit = 0;

        /* Resolve UTF-16 Surrogate Pairs to a flat 32-bit Unicode Codepoint */
        if (wc >= 0xD800 && wc <= 0xDBFF) {
            if (src >= src_end) {
                if (lpbUnmapped) *lpbUnmapped = TRUE;
                break;
            }
            {
                wchar_t low = *src++;
                cp_val = 0x10000 + ((wc - 0xD800) << 10) + (low - 0xDC00);
            }
        } else {
            cp_val = wc;
        }

        /* 'CPB2' 1 MB -> 2 codepoint mappings: match cp1 + a following cp2 */
        if (ctx->expansion_count != 0 && cp_val <= 0xFFFF && src < src_end) {
            unsigned short next = (unsigned short)(*src);
            unsigned long ei;
            for (ei = 0; ei < ctx->expansion_count; ei++) {
                if ((unsigned long)ctx->expansions[ei].cp1 == cp_val
                    && (unsigned long)ctx->expansions[ei].cp2 == (unsigned long)next) {
                    unsigned short mb = ctx->expansions[ei].mb_val;
                    if (dest) {
                        if (written + 2 > dest_max) break;
                        dest[written++] = (unsigned char)(mb >> 8);
                        dest[written++] = (unsigned char)(mb & 0xFF);
                    } else { written += 2; }
                    src++; /* consume the second codepoint */
                    expansion_hit = 1;
                    break;
                }
            }
        }
        if (expansion_hit) continue;

        /* GB18030 Encoding Logic Injection Path */
        if (ctx->is_gb18030) {
            unsigned short page_idx = 0;
            unsigned long trie_dbcs = 0;
            unsigned long page_num = cp_val >> 8;

            /* Guard directory access against structural table bounds */
            if (page_num < 0x100) {
                page_idx = ctx->wchar_directory[page_num];
                if (page_idx != 0xFFFF) {
                    trie_dbcs = ctx->wchar_page_pool[page_idx * 256 + (cp_val & 0xFF)];
                }
            }

            if (trie_dbcs != 0) {
                if (trie_dbcs <= 0xFF) {
                    if (dest) { if (written + 1 > dest_max) break; dest[written++] = (unsigned char)trie_dbcs; } else { written++; }
                } else {
                    if (dest) {
                        if (written + 2 > dest_max) break;
                        dest[written++] = (unsigned char)(trie_dbcs >> 8);
                        dest[written++] = (unsigned char)(trie_dbcs & 0xFF);
                    } else { written += 2; }
                }
            } else {
                /* Trie miss indicates target falls into 4-byte algorithmic space */
                long left = 0;
                long right = (long)ctx->gb_range_count - 1;
                int found = 0;
                unsigned char b4, b3, b2, b1;
                unsigned long idx = 0;
                if (cp_val >= 0x10000UL && cp_val <= 0x10FFFFUL) {
                    /* Supplementary-plane codepoints map algorithmically */
                    idx = cp_val - 0x10000UL + GB18030_SUPP_INDEX_BASE;
                    b4 = (unsigned char)(0x30 + (idx % 10)); idx /= 10;
                    b3 = (unsigned char)(0x81 + (idx % 126)); idx /= 126;
                    b2 = (unsigned char)(0x30 + (idx % 10)); idx /= 10;
                    b1 = (unsigned char)(0x81 + idx);

                    if (dest) {
                        if (written + 4 > dest_max) break;
                        dest[written++] = b1; dest[written++] = b2;
                        dest[written++] = b3; dest[written++] = b4;
                    } else { written += 4; }
                    found = 1;
                }
                while (!found && left <= right) {
                    long mid = left + (right - left) / 2;
                    const GB18030Range* r = &ctx->gb_ranges[mid];
                    unsigned long r_len = r->end_index - r->start_index;
                    if (cp_val >= r->start_unicode && cp_val <= (r->start_unicode + r_len)) {
                        idx = r->start_index + (cp_val - r->start_unicode);
                        b4 = (unsigned char)(0x30 + (idx % 10)); idx /= 10;
                        b3 = (unsigned char)(0x81 + (idx % 126)); idx /= 126;
                        b2 = (unsigned char)(0x30 + (idx % 10)); idx /= 10;
                        b1 = (unsigned char)(0x81 + idx);

                        if (dest) {
                            if (written + 4 > dest_max) break;
                            dest[written++] = b1; dest[written++] = b2;
                            dest[written++] = b3; dest[written++] = b4;
                        } else { written += 4; }
                        found = 1; break;
                    }
                    if (r->start_unicode < cp_val) left = mid + 1;
                    else right = mid - 1;
                }
                if (!found) {
                    if (lpbUnmapped) *lpbUnmapped = TRUE;
                    if (dest) { if (written + 1 > dest_max) break; dest[written++] = (unsigned char)ctx->def_char; } else { written++; }
                }
            }
            continue;
        }

        /* Native MultiByte Lookups */
        {
            unsigned long target_mb = 0;
            BOOL is_unmapped_char = FALSE;
            unsigned long page_num = cp_val >> 8;

            /* Case A: Character lives in the BMP -> Fast O(1) 2-Tier Array Lookup */
            if (page_num < 0x100) {
                unsigned short page_idx = ctx->wchar_directory[page_num];

                if (page_idx != 0xFFFF) {
                    target_mb = ctx->wchar_page_pool[page_idx * 256 + (cp_val & 0xFF)];
                    if (target_mb == 0 && cp_val != 0) {
                        is_unmapped_char = TRUE;
                    }
                } else {
                    is_unmapped_char = TRUE; 
                }
            } 
            /* Case B: Non-BMP Character (Plane 2 / Ext B) -> Target Binary Search */
            else if (cp_val > 0xFFFF && ctx->ext_b_table && ctx->ext_b_count > 0) {
                long left = 0;
                long right = (long)ctx->ext_b_count - 1;
                int found = 0;

                while (left <= right) {
                    long mid = left + (right - left) / 2;
                    const ExtBMapping* entry = &ctx->ext_b_table[mid];

                    if (entry->unicode == cp_val) {
                        target_mb = entry->mb_val;
                        found = 1;
                        break;
                    }
                    if (entry->unicode < cp_val) {
                        left = mid + 1;
                    } else {
                        right = mid - 1;
                    }
                }

                if (!found) is_unmapped_char = TRUE;
            } 
            else {
                is_unmapped_char = TRUE;
            }

            if (is_unmapped_char) {
                if (lpbUnmapped) *lpbUnmapped = TRUE;
                target_mb = ctx->def_char; /* fallback string */
            }

            /* State-dependent structural serialization step */
            if (ctx->is_stateful_ebcdic) {
                if (target_mb <= 0xFF) {
                    if (ebcdic_mode == EBCDIC_MODE_DBCS) {
                        if (dest) { if (written + 1 > dest_max) break; dest[written++] = 0x0F; } else { written++; }
                        ebcdic_mode = EBCDIC_MODE_SBCS;
                    }
                    if (dest) { if (written + 1 > dest_max) break; dest[written++] = (unsigned char)target_mb; } else { written++; }
                } else {
                    if (ebcdic_mode == EBCDIC_MODE_SBCS) {
                        if (dest) { if (written + 1 > dest_max) break; dest[written++] = 0x0E; } else { written++; }
                        ebcdic_mode = EBCDIC_MODE_DBCS;
                    }
                    if (dest) {
                        if (written + 2 > dest_max) break;
                        dest[written++] = (unsigned char)(target_mb >> 8);
                        dest[written++] = (unsigned char)(target_mb & 0xFF);
                    } else { written += 2; }
                }
            } else {
                /* Standard Stateless MultiByte Writer (Shift-JIS, Big5-HKSCS, etc.) */
                if (target_mb > 0xFFFFFF) {
                    /* 4-byte sequence (e.g., EUC-TW) */
                    if (dest) {
                        if (written + 3 >= dest_max) break;
                        dest[written++] = (unsigned char)((target_mb >> 24) & 0xFF);
                        dest[written++] = (unsigned char)((target_mb >> 16) & 0xFF);
                        dest[written++] = (unsigned char)((target_mb >> 8)  & 0xFF);
                        dest[written++] = (unsigned char)(target_mb & 0xFF);
                    } else written += 4;
                } 
                else if (target_mb > 0xFFFF) {
                    /* 3-byte sequence (e.g., EUC-JP) */
                    if (dest) {
                        if (written + 2 >= dest_max) break;
                        dest[written++] = (unsigned char)((target_mb >> 16) & 0xFF);
                        dest[written++] = (unsigned char)((target_mb >> 8)  & 0xFF);
                        dest[written++] = (unsigned char)(target_mb & 0xFF);
                    } else written += 3;
                } 
                else if (target_mb > 0xFF) {
                    /* 2-byte sequence (Standard DBCS) */
                    if (dest) {
                        if (written + 1 >= dest_max) break;
                        dest[written++] = (unsigned char)((target_mb >> 8) & 0xFF);
                        dest[written++] = (unsigned char)(target_mb & 0xFF);
                    } else written += 2;
                } 
                else {
                    /* 1-byte sequence (ASCII / SBCS) */
                    if (dest) {
                        if (written >= dest_max) break;
                        dest[written++] = (unsigned char)(target_mb & 0xFF);
                    } else written += 1;
                }
            }
        }
    }
    return written;
}
