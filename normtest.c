/* normtest.c - Unicode NormalizationTest.txt conformance harness.
 *
 * Usage:
 *   gcc -o normtest.exe normtest.c gmbxwc_norm.c gmbxwc.c gmbxwc_lz0.c
 *   normtest NORM.DAT unicode\NormalizationTest.txt
 *
 * Checks the four forms (NFC/NFD/NFKC/NFKD) against every line of the
 * official test file. Exit code 0 means all checks passed.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gmbxwc_norm.h"

#define MAX_CPS 64
#define MAX_UNITS 512

static unsigned long ParseCps(const char* s, unsigned long* out, unsigned long max) {
    unsigned long n = 0;
    char* end;
    while (*s != '\0' && n < max) {
        while (*s == ' ' || *s == '\t') s++;
        if (*s == '\0') break;
        out[n++] = strtoul(s, &end, 16);
        if (end == s) break;
        s = end;
    }
    return n;
}

static unsigned long ToUtf16(const unsigned long* cps, unsigned long n, wchar_t* out) {
    unsigned long i;
    unsigned long w = 0;
    for (i = 0; i < n; i++) {
        unsigned long cp = cps[i];
        if (cp > 0xFFFFUL) {
            cp -= 0x10000UL;
            out[w++] = (wchar_t)(0xD800UL + (cp >> 10));
            out[w++] = (wchar_t)(0xDC00UL + (cp & 0x3FFUL));
        } else {
            out[w++] = (wchar_t)cp;
        }
    }
    return w;
}

static int g_failures = 0;
static int g_checks = 0;
static int g_line = 0;

static void Expect(const GmbxwcNormalizer* norm, unsigned long form,
                   const unsigned long* in, unsigned long in_n,
                   const unsigned long* exp, unsigned long exp_n,
                   const char* what) {
    wchar_t win[MAX_UNITS];
    wchar_t want[MAX_UNITS];
    wchar_t* got;
    unsigned long in_len;
    unsigned long want_len;
    unsigned long need;
    unsigned long got_len;
    unsigned long i;
    int equal;

    in_len = ToUtf16(in, in_n, win);
    want_len = ToUtf16(exp, exp_n, want);
    need = NormalizeUTF16(norm, win, in_len, form, NULL, 0);
    got = (wchar_t*)malloc((need + 1) * sizeof(wchar_t));
    if (got == NULL) exit(2);
    got_len = NormalizeUTF16(norm, win, in_len, form, got, need);
    g_checks++;
    equal = (got_len == want_len);
    if (equal) {
        for (i = 0; i < want_len; i++) {
            if (got[i] != want[i]) { equal = 0; break; }
        }
    }
    if (!equal) {
        g_failures++;
        if (g_failures <= 10) {
            printf("line %d %s: got %lu [", g_line, what, got_len);
            for (i = 0; i < got_len && i < 24; i++) printf("%04lX ", (unsigned long)got[i]);
            printf("] want %lu [", want_len);
            for (i = 0; i < want_len && i < 24; i++) printf("%04lX ", (unsigned long)want[i]);
            printf("]\n");
        }
    }
    free(got);
}

int main(int argc, char** argv) {
    FILE* fp;
    unsigned char* blob;
    long blob_len;
    GmbxwcNormalizer* norm;
    char line[8192];
    unsigned long c[5][MAX_CPS];
    unsigned long cn[5];

    if (argc < 3) {
        printf("usage: normtest <NORM.DAT> <NormalizationTest.txt>\n");
        return 1;
    }
    fp = fopen(argv[1], "rb");
    if (!fp) return 2;
    fseek(fp, 0, SEEK_END);
    blob_len = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    blob = (unsigned char*)malloc((size_t)blob_len);
    if (blob == NULL || fread(blob, 1, (size_t)blob_len, fp) != (size_t)blob_len) {
        fclose(fp);
        return 2;
    }
    fclose(fp);
    norm = InitUnicodeNormalizer(blob);
    if (norm == NULL) {
        printf("InitUnicodeNormalizer failed\n");
        free(blob);
        return 2;
    }

    fp = fopen(argv[2], "r");
    if (fp == NULL) {
        FreeUnicodeNormalizer(norm);
        free(blob);
        return 2;
    }
    while (fgets(line, sizeof(line), fp) != NULL) {
        char* hash = strchr(line, '#');
        char* p;
        char* start;
        int nf = 0;
        g_line++;
        if (hash != NULL) *hash = '\0';
        if (line[0] == '@' || line[0] == '\0' || line[0] == '\n') continue;
        start = line;
        for (p = line; *p != '\0' && nf < 5; p++) {
            if (*p == ';') {
                *p = '\0';
                cn[nf] = ParseCps(start, c[nf], MAX_CPS);
                nf++;
                start = p + 1;
            }
        }
        if (nf < 5) continue;

        Expect(norm, GMBXWC_NFC,  c[0], cn[0], c[1], cn[1], "NFC(c1)=c2");
        Expect(norm, GMBXWC_NFC,  c[1], cn[1], c[1], cn[1], "NFC(c2)=c2");
        Expect(norm, GMBXWC_NFC,  c[2], cn[2], c[1], cn[1], "NFC(c3)=c2");
        Expect(norm, GMBXWC_NFC,  c[3], cn[3], c[3], cn[3], "NFC(c4)=c4");
        Expect(norm, GMBXWC_NFC,  c[4], cn[4], c[3], cn[3], "NFC(c5)=c4");

        Expect(norm, GMBXWC_NFD,  c[0], cn[0], c[2], cn[2], "NFD(c1)=c3");
        Expect(norm, GMBXWC_NFD,  c[1], cn[1], c[2], cn[2], "NFD(c2)=c3");
        Expect(norm, GMBXWC_NFD,  c[2], cn[2], c[2], cn[2], "NFD(c3)=c3");
        Expect(norm, GMBXWC_NFD,  c[3], cn[3], c[4], cn[4], "NFD(c4)=c5");
        Expect(norm, GMBXWC_NFD,  c[4], cn[4], c[4], cn[4], "NFD(c5)=c5");

        Expect(norm, GMBXWC_NFKC, c[0], cn[0], c[3], cn[3], "NFKC(c1)=c4");
        Expect(norm, GMBXWC_NFKC, c[1], cn[1], c[3], cn[3], "NFKC(c2)=c4");
        Expect(norm, GMBXWC_NFKC, c[2], cn[2], c[3], cn[3], "NFKC(c3)=c4");
        Expect(norm, GMBXWC_NFKC, c[3], cn[3], c[3], cn[3], "NFKC(c4)=c4");
        Expect(norm, GMBXWC_NFKC, c[4], cn[4], c[3], cn[3], "NFKC(c5)=c4");

        Expect(norm, GMBXWC_NFKD, c[0], cn[0], c[4], cn[4], "NFKD(c1)=c5");
        Expect(norm, GMBXWC_NFKD, c[1], cn[1], c[4], cn[4], "NFKD(c2)=c5");
        Expect(norm, GMBXWC_NFKD, c[2], cn[2], c[4], cn[4], "NFKD(c3)=c5");
        Expect(norm, GMBXWC_NFKD, c[3], cn[3], c[4], cn[4], "NFKD(c4)=c5");
        Expect(norm, GMBXWC_NFKD, c[4], cn[4], c[4], cn[4], "NFKD(c5)=c5");
    }
    fclose(fp);
    printf("checks=%d failures=%d\n", g_checks, g_failures);
    FreeUnicodeNormalizer(norm);
    free(blob);
    return g_failures ? 3 : 0;
}
