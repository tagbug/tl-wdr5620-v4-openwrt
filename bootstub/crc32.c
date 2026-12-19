#include "crc32.h"

static uint32_t crc_table[256];
static int crc_ready;

void crc32_init(void)
{
	uint32_t i;
	if (crc_ready)
		return;
	for (i = 0; i < 256u; i++) {
		uint32_t c = i;
		int b;
		for (b = 0; b < 8; b++)
			c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
		crc_table[i] = c;
	}
	crc_ready = 1;
}

uint32_t crc32_calc(uint32_t init, const void *buf, size_t len)
{
	const uint8_t *p = (const uint8_t *)buf;
	uint32_t c = ~init;
	size_t i;

	if (!crc_ready)
		crc32_init();

	for (i = 0; i < len; i++)
		c = crc_table[(c ^ p[i]) & 0xffu] ^ (c >> 8);

	return ~c;
}
