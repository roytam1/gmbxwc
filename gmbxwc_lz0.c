/* gmbxwc_lz0.c - the one translation unit that compiles the vendored LZ0
 * decompressor. Everything else only includes the header for prototypes
 * (see third_party/lz0/README.md for provenance and local patches).
 *
 * Keep this file in every link that includes gmbxwc.c.
 */
#define LZ0DEC_IMPLEMENTATION
#include "third_party/lz0/lz0dec_min.h"
