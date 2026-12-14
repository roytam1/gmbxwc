#ifndef _GMBXWC_INTERNAL_H_
#define _GMBXWC_INTERNAL_H_

/* Decodes a 'CPLZ' container into a malloc'd raw blob. Returns NULL when the
   input is not a packed container or cannot be decoded. Shared by the codec,
   the normalizer and the DLL glues; not a public API (not in gmbxwc.def). */
unsigned char* GmbxwcUnpackBlob(const unsigned char* blob);

#endif /* _GMBXWC_INTERNAL_H_ */
