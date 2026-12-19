#include <stdint.h>
#include "crc32.h"
#include "uimage.h"
#include "uart.h"

extern void flush_icache_dcache(uint32_t start, uint32_t len);
extern void flush_dcache_range(uint32_t start, uint32_t len);

#define RELOC_BASE		0x83800000u
#define RAM_BASE		0x80000000u
#define FLASH_RADIO_5G_ADDR	0xBC01FA00u
#define FLASH_UIMAGE_ADDR	0xBC030000u
#define FLASH_UIMAGE_MAX	0x00FD0000u
#define CHAIN_STAGE_MAX		0x01800000u

#ifndef MODE_CHAINLOADER
static uint32_t read_be32_raw(uint32_t addr)
{
	const uint8_t *p = (const uint8_t *)(uintptr_t)addr;
	return ((uint32_t)p[0] << 24) |
	       ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) |
	       (uint32_t)p[3];
}
#endif

static void fail_halt(const char *msg, int code)
{
	uart_puts("ERR: ");
	uart_puts(msg);
	uart_puts(" (0x");
	uart_puthex32((uint32_t)code);
	uart_puts(")\n");
	for (;;)
		;
}

typedef void (*kernel_entry_fn)(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3);

void stub_main(uint32_t appended_uimage_addr)
{
	struct uimage_info kinfo;
	size_t klen = 0;
	uint32_t src_addr;
	uint32_t ram_limit = RELOC_BASE;
	size_t max_payload;
	uint32_t total_in = 0;
	uint32_t staged_addr;
	int rc;
#ifndef MODE_CHAINLOADER
	struct uimage_info rinfo;
	int has_initrd = 0;
	uint32_t initrd_off = 0;
#endif

	crc32_init();

#ifdef MODE_CHAINLOADER
	(void)appended_uimage_addr;
	src_addr = FLASH_UIMAGE_ADDR;
	max_payload = FLASH_UIMAGE_MAX;
	uart_puts("\n[wdr5620-stub] chainloader @0x");
	uart_puthex32(RELOC_BASE);
	uart_puts(" src=0x");
	uart_puthex32(src_addr);
	uart_putc('\n');

	/*
	 * Validate the 64-byte uImage header first, then stage the compressed
	 * kernel uImage from uncached SPI XIP (KSEG1) into cached KSEG0 RAM
	 * using 32-bit word reads so CRC32 + LZMA execute at full CPU speed.
	 */
	{
		uint32_t hdr_words[UIMAGE_HDR_SIZE / 4u];
		const volatile uint32_t *fs = (const volatile uint32_t *)(uintptr_t)src_addr;
		uint32_t *dst_w;
		uint32_t i, words;

		for (i = 0; i < UIMAGE_HDR_SIZE / 4u; i++)
			hdr_words[i] = fs[i];

		rc = uimage_parse_header((const uint8_t *)hdr_words, max_payload, &kinfo);
		if (rc != UIMAGE_OK)
			fail_halt("flash hdr", rc);

		total_in = (UIMAGE_HDR_SIZE + kinfo.size + 3u) & ~3u;
		if (total_in > CHAIN_STAGE_MAX)
			fail_halt("flash img too big", (int)total_in);

		staged_addr = (RELOC_BASE - total_in) & ~15u;
		dst_w = (uint32_t *)(uintptr_t)staged_addr;
		words = total_in >> 2;
		for (i = 0; i < words; i++)
			dst_w[i] = fs[i];

		src_addr = staged_addr;
		ram_limit = staged_addr;
		max_payload = total_in;
		uart_puts("[wdr5620-stub] staged=0x");
		uart_puthex32(staged_addr);
		uart_puts(" bytes=0x");
		uart_puthex32(total_in);
		uart_putc('\n');
	}
#else
	src_addr = appended_uimage_addr;
	if (src_addr < RAM_BASE || src_addr >= RELOC_BASE)
		fail_halt("bad ram src", (int)src_addr);
	max_payload = (size_t)(RELOC_BASE - src_addr - UIMAGE_HDR_SIZE);
	uart_puts("\n[wdr5620-stub] ramboot @0x");
	uart_puthex32(RELOC_BASE);
	uart_puts(" src=0x");
	uart_puthex32(src_addr);
	uart_putc('\n');

	/*
	 * Verify kernel uImage (and optional second initrd uImage) first, then
	 * stage the compressed blob to high RAM right below RELOC_BASE so
	 * decompressing kernel to 0x80000000 never overwrites its own input.
	 */
	rc = uimage_parse_and_verify((const uint8_t *)(uintptr_t)src_addr,
				     max_payload, &kinfo);
	if (rc != UIMAGE_OK)
		fail_halt("kernel hdr/crc", rc);

	total_in = (UIMAGE_HDR_SIZE + kinfo.size + 3u) & ~3u;
	if (src_addr + total_in + UIMAGE_HDR_SIZE < RELOC_BASE &&
	    read_be32_raw(src_addr + total_in) == UIMAGE_MAGIC) {
		size_t rmax = (size_t)(RELOC_BASE - (src_addr + total_in) - UIMAGE_HDR_SIZE);
		rc = uimage_parse_and_verify((const uint8_t *)(uintptr_t)(src_addr + total_in),
					     rmax, &rinfo);
		if (rc != UIMAGE_OK)
			fail_halt("initrd hdr/crc", rc);
		has_initrd = 1;
		initrd_off = total_in;
		total_in += (UIMAGE_HDR_SIZE + rinfo.size + 3u) & ~3u;
	}

	if (total_in >= RELOC_BASE - RAM_BASE)
		fail_halt("payload too big", (int)total_in);

	staged_addr = (RELOC_BASE - total_in) & ~15u;
	{
		const uint8_t *s = (const uint8_t *)(uintptr_t)src_addr;
		uint8_t *d = (uint8_t *)(uintptr_t)staged_addr;
		uint32_t i;
		if (d > s && d < s + total_in) {
			for (i = total_in; i > 0; i--)
				d[i - 1] = s[i - 1];
		} else {
			for (i = 0; i < total_in; i++)
				d[i] = s[i];
		}
	}
	src_addr = staged_addr;
	ram_limit = staged_addr;
	max_payload = total_in;
	uart_puts("[wdr5620-stub] staged=0x");
	uart_puthex32(staged_addr);
	uart_puts(" bytes=0x");
	uart_puthex32(total_in);
	uart_putc('\n');
#endif

	rc = uimage_load((const uint8_t *)(uintptr_t)src_addr,
			 max_payload, RAM_BASE, ram_limit,
			 (void *)0, &kinfo, &klen);
	if (rc != UIMAGE_OK)
		fail_halt("kernel uImage", rc);

	if (kinfo.ep < RAM_BASE || kinfo.ep >= ram_limit)
		fail_halt("bad ep", (int)kinfo.ep);

	uart_puts("[wdr5620-stub] kernel: ");
	uart_puts(kinfo.name);
	uart_puts(" load=0x");
	uart_puthex32(kinfo.load);
	uart_puts(" len=0x");
	uart_puthex32((uint32_t)klen);
	uart_puts(" ep=0x");
	uart_puthex32(kinfo.ep);
	uart_putc('\n');

	rc = patch_mt7663_eeprom((uint8_t *)(uintptr_t)kinfo.load, klen,
				 (const uint8_t *)(uintptr_t)FLASH_RADIO_5G_ADDR);
	if (rc > 0) {
		uart_puts("[wdr5620-stub] 5G eeprom patched from 0xbc01fa00 magic=0x");
		uart_puthex32((uint32_t)rc);
		uart_putc('\n');
	} else {
		uart_puts("[wdr5620-stub] WARN: 5G eeprom not patched rc=0x");
		uart_puthex32((uint32_t)rc);
		uart_putc('\n');
	}

	flush_icache_dcache(kinfo.load, (uint32_t)klen);

#ifndef MODE_CHAINLOADER
	if (has_initrd) {
		size_t rlen = 0;
		rc = uimage_load((const uint8_t *)(uintptr_t)(src_addr + initrd_off),
				 max_payload - initrd_off, RAM_BASE, ram_limit,
				 (void *)0, &rinfo, &rlen);
		if (rc != UIMAGE_OK)
			fail_halt("initrd uImage", rc);
		uart_puts("[wdr5620-stub] initrd: load=0x");
		uart_puthex32(rinfo.load);
		uart_puts(" len=0x");
		uart_puthex32((uint32_t)rlen);
		uart_putc('\n');
		flush_dcache_range(rinfo.load, (uint32_t)rlen);
	}
#endif

	uart_puts("[wdr5620-stub] jumping to kernel...\n");
	((kernel_entry_fn)(uintptr_t)kinfo.ep)(0u, 0u, 0u, 0u);

	for (;;)
		;
}
