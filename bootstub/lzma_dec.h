#ifndef WDR5620_LZMA_DEC_H
#define WDR5620_LZMA_DEC_H

#include <stddef.h>
#include <stdint.h>

#define LZMA_OK		0
#define LZMA_ERR_HDR	1
#define LZMA_ERR_PROPS	2
#define LZMA_ERR_DATA	3
#define LZMA_ERR_SIZE	4

int lzma_alone_decompress(const uint8_t *src, size_t src_len,
			  uint8_t *dst, size_t dst_cap, size_t *out_len);

#endif
