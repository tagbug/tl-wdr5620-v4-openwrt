#ifndef WDR5620_CRC32_H
#define WDR5620_CRC32_H

#include <stddef.h>
#include <stdint.h>

void crc32_init(void);
uint32_t crc32_calc(uint32_t init, const void *buf, size_t len);

#endif
