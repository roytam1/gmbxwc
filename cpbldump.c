#include <stdio.h>
#include "gmbxwc.h"


int main(int argc, char** argv) {
	CodePageContext* cnvCtx;
	unsigned char* cnvCPBL;
	unsigned long i, fsize, frsize;
	FILE *fp;

	if(argc < 2) {
		printf("%s <CPBL-data-file>\n", argv[0]);
		return 1;
	}

	/* read and init CPBL context */
	fp = fopen(argv[1], "rb");
	fseek(fp, 0, SEEK_END);
	fsize = ftell(fp);
	fseek(fp, 0, SEEK_SET);

	cnvCPBL = (unsigned char*)malloc(fsize);
	if(!cnvCPBL) {
		printf("unable to allocate memory for CPBL\n");
		return 1;
	}
	frsize = fread(cnvCPBL, 1, fsize, fp);
	fclose(fp);
	if(frsize!=fsize) {
		printf("unable to read CPBL (%d vs %d)\n",fsize,frsize);
		return 1;
	}

	cnvCtx = InitCodePageConverter(cnvCPBL);
	if(!cnvCtx || !cnvCtx->is_valid) {
		printf("unable to init CPBL (invalid or truncated table)\n");
		FreeCodePageConverter(cnvCtx);
		free(cnvCPBL);
		return 1;
	}

    printf("ctx->is_valid = %d\n",cnvCtx->is_valid);
    printf("ctx->magic = %08x\n",cnvCtx->magic);
    printf("ctx->code_page = %d\n",cnvCtx->code_page);
    printf("ctx->is_stateful_ebcdic = %d\n",cnvCtx->is_stateful_ebcdic);
    printf("ctx->is_gb18030 = %d\n",cnvCtx->is_gb18030);
    printf("ctx->is_32bit_pool = %d\n",cnvCtx->is_32bit_pool);

    printf("ctx->trail_windows = %08x\n", cnvCtx->trail_windows);
    printf("ctx->pool16 = %08x\n", cnvCtx->pool16);
    printf("ctx->pool32 = %08x\n", cnvCtx->pool32);
    printf("ctx->wchar_directory = %08x\n", cnvCtx->wchar_directory);
    printf("ctx->wchar_page_pool = %08x\n", cnvCtx->wchar_page_pool);
    printf("ctx->def_char = %d\n", cnvCtx->def_char);
    printf("ctx->expansion_count = %d\n", cnvCtx->expansion_count);

	if (cnvCtx->is_gb18030) {
		printf("\n...GB18030 mode...\n\n");
		printf("ctx->gb_range_count = %d\n",cnvCtx->gb_range_count);
		printf("ctx->gb_ranges = %08x\n",cnvCtx->gb_ranges);
	}
	else if (cnvCtx->is_stateful_ebcdic) {
		printf("\n...Stateful EBCDIC mode...\n\n");
		printf("ctx->sbcs_table = %08x\n",cnvCtx->sbcs_table);
		printf("ctx->dbcs_first_byte_table = %08x\n",cnvCtx->dbcs_first_byte_table);

		for(i=0; i < 256; i++) {
			printf(" ctx->sbcs_table[0x%2x] = %04x\n",i,cnvCtx->sbcs_table[i]);
		}

	}
	else {
		printf("\n...Standard Stateless mode...\n\n");
		printf("ctx->ext_b_count = %d\n",cnvCtx->ext_b_count);
		printf("ctx->ext_b_table = %08x\n",cnvCtx->ext_b_table);
	}

	for(i=0; i < 256; i++) {
		unsigned short w_idx = cnvCtx->dbcs_lead_table[i] & 0x7FFF;

		printf(" ctx->dbcs_lead_table[0x%02x] = %04x\n",i,cnvCtx->dbcs_lead_table[i]);
		if(cnvCtx->dbcs_lead_table[i]) {
			ResourceTrailWindow w = cnvCtx->trail_windows[w_idx];
			printf("  ctx->trail_windows[0x%02x] = (%02x, %02x, %08x)\n",i,w.min_trail,w.max_trail,w.pool_offset);
		}
	}

	/* free all memory */
	FreeCodePageConverter(cnvCtx);
	free(cnvCPBL);
	return 0;
}
