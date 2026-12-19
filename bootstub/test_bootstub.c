#include <stdint.h>
#include <stddef.h>
#include "crc32.h"
#include "lzma_dec.h"
#include "uimage.h"

/*
 * Freestanding unit test for crc32, lzma_dec, and uimage parsing/loading.
 * Runs both on host and under qemu-mipsel-static (via raw Linux O32 syscalls).
 */

#ifdef __mips__
static void sys_write(int fd, const void *buf, size_t len)
{
	register long a0 __asm__("a0") = fd;
	register long a1 __asm__("a1") = (long)buf;
	register long a2 __asm__("a2") = (long)len;
	register long v0 __asm__("v0") = 4004; /* __NR_write */
	__asm__ __volatile__("syscall"
			     : "+r"(v0), "+r"(a0)
			     : "r"(a1), "r"(a2)
			     : "a3", "memory");
}

static __attribute__((noreturn)) void sys_exit(int code)
{
	register long a0 __asm__("a0") = code;
	register long v0 __asm__("v0") = 4001; /* __NR_exit */
	__asm__ __volatile__("syscall"
			     : "+r"(v0)
			     : "r"(a0)
			     : "memory");
	for (;;)
		;
}
#else
#include <unistd.h>
#include <stdlib.h>
static void sys_write(int fd, const void *buf, size_t len)
{
	ssize_t r = write(fd, buf, len);
	(void)r;
}
static void sys_exit(int code) { exit(code); }
#endif

static size_t my_strlen(const char *s)
{
	size_t n = 0;
	while (s[n])
		n++;
	return n;
}

static void print_str(const char *s)
{
	sys_write(1, s, my_strlen(s));
}

static void print_hex(uint32_t v)
{
	static const char hex[] = "0123456789abcdef";
	char buf[11];
	int i;
	buf[0] = '0';
	buf[1] = 'x';
	for (i = 0; i < 8; i++)
		buf[2 + i] = hex[(v >> ((7 - i) * 4)) & 0xfu];
	buf[10] = '\0';
	print_str(buf);
}

static void fail(const char *msg, uint32_t got, uint32_t exp)
{
	print_str("FAIL: ");
	print_str(msg);
	print_str(" got=");
	print_hex(got);
	print_str(" exp=");
	print_hex(exp);
	print_str("\n");
	sys_exit(1);
}

static void write_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static void build_test_uimage(uint8_t *buf, uint32_t load, uint32_t ep,
			      uint8_t arch, uint8_t comp,
			      const uint8_t *payload, uint32_t plen)
{
	uint32_t i, hcrc, dcrc;
	for (i = 0; i < UIMAGE_HDR_SIZE; i++)
		buf[i] = 0;
	write_be32(buf + 0, UIMAGE_MAGIC);
	write_be32(buf + 12, plen);
	write_be32(buf + 16, load);
	write_be32(buf + 20, ep);
	dcrc = crc32_calc(0u, payload, plen);
	write_be32(buf + 24, dcrc);
	buf[28] = 5;    /* IH_OS_LINUX */
	buf[29] = arch;
	buf[30] = IH_TYPE_KERNEL;
	buf[31] = comp;
	buf[32] = 'T';
	buf[33] = 'e';
	buf[34] = 's';
	buf[35] = 't';
	hcrc = crc32_calc(0u, buf, UIMAGE_HDR_SIZE);
	write_be32(buf + 4, hcrc);
	for (i = 0; i < plen; i++)
		buf[UIMAGE_HDR_SIZE + i] = payload[i];
}

/*
 * Known LZMA_ALONE stream encoding "Hello TL-WDR5620 v4! Hello TL-WDR5620 v4!\n"
 * (42 bytes), props=0x5d (lc=3,lp=0,pb=2), dict=0x800000.
 * Embedded with exact uncomp_size=42 AND tested with unknown size (0xFFFFFFFFFFFFFFFF).
 */
static const uint8_t expected_plain[] = "Hello TL-WDR5620 v4! Hello TL-WDR5620 v4!\n";

/* Generated dynamically or provided below; we test using a real LZMA stream generated at build time */
#include "test_lzma_vectors.h"

int main(void)
{
	uint32_t crc;
	uint8_t out[256];
	uint8_t uimg[512];
	uint8_t unk_lzma[sizeof(vec_lzma_eos)];
	struct uimage_info info;
	size_t out_len = 0;
	int rc;
	size_t i;

	crc32_init();

	/* 1. Standard CRC32 test vector */
	crc = crc32_calc(0u, "123456789", 9);
	if (crc != 0xCBF43926u)
		fail("crc32('123456789')", crc, 0xCBF43926u);

	/* 2. LZMA_ALONE with explicit size */
	for (i = 0; i < sizeof(out); i++)
		out[i] = 0xAA;
	rc = lzma_alone_decompress(vec_lzma_known, sizeof(vec_lzma_known),
				   out, sizeof(out), &out_len);
	if (rc != LZMA_OK)
		fail("lzma known rc", (uint32_t)rc, LZMA_OK);
	if (out_len != sizeof(vec_plain))
		fail("lzma known len", (uint32_t)out_len, (uint32_t)sizeof(vec_plain));
	for (i = 0; i < sizeof(vec_plain); i++) {
		if (out[i] != vec_plain[i])
			fail("lzma known byte", out[i], vec_plain[i]);
	}

	/* 3. LZMA_ALONE with unknown size (0xFFFFFFFFFFFFFFFF) + EOS marker */
	for (i = 0; i < sizeof(vec_lzma_eos); i++)
		unk_lzma[i] = vec_lzma_eos[i];
	for (i = 0; i < sizeof(out); i++)
		out[i] = 0x55;
	rc = lzma_alone_decompress(unk_lzma, sizeof(unk_lzma),
				   out, sizeof(out), &out_len);
	if (rc != LZMA_OK)
		fail("lzma eos rc", (uint32_t)rc, LZMA_OK);
	if (out_len != sizeof(vec_plain))
		fail("lzma eos len", (uint32_t)out_len, (uint32_t)sizeof(vec_plain));
	for (i = 0; i < sizeof(vec_plain); i++) {
		if (out[i] != vec_plain[i])
			fail("lzma eos byte", out[i], vec_plain[i]);
	}

	/* 4. Negative LZMA tests: truncated stream & undersized buffer */
	rc = lzma_alone_decompress(vec_lzma_known, 20, out, sizeof(out), &out_len);
	if (rc == LZMA_OK)
		fail("lzma truncated should fail", (uint32_t)rc, 1);

	rc = lzma_alone_decompress(vec_lzma_known, sizeof(vec_lzma_known),
				   out, 8, &out_len);
	if (rc != LZMA_ERR_SIZE)
		fail("lzma small cap", (uint32_t)rc, LZMA_ERR_SIZE);

	/* 5. Valid uImage header-only parse & full LZMA load into dst_override */
	build_test_uimage(uimg, 0x80000000u, 0x80000000u, IH_ARCH_MIPS, IH_COMP_LZMA,
			  vec_lzma_known, sizeof(vec_lzma_known));
	rc = uimage_parse_header(uimg, sizeof(uimg) - UIMAGE_HDR_SIZE, &info);
	if (rc != UIMAGE_OK || info.size != sizeof(vec_lzma_known))
		fail("uimage_parse_header", (uint32_t)rc, UIMAGE_OK);
	for (i = 0; i < sizeof(out); i++)
		out[i] = 0;
	rc = uimage_load(uimg, sizeof(uimg) - UIMAGE_HDR_SIZE,
			 0x80000000u, 0x83800000u, out, &info, &out_len);
	if (rc != UIMAGE_OK)
		fail("uimage_load rc", (uint32_t)rc, UIMAGE_OK);
	if (out_len != sizeof(vec_plain))
		fail("uimage_load len", (uint32_t)out_len, (uint32_t)sizeof(vec_plain));
	for (i = 0; i < sizeof(vec_plain); i++) {
		if (out[i] != vec_plain[i])
			fail("uimage_load byte", out[i], vec_plain[i]);
	}

	/* 6. Negative uImage tests: bad magic, bad hcrc, bad dcrc, wrong arch, bad range */
	uimg[0] ^= 0xff;
	rc = uimage_parse_and_verify(uimg, sizeof(uimg) - UIMAGE_HDR_SIZE, &info);
	if (rc != UIMAGE_ERR_MAGIC)
		fail("uimage bad magic", (uint32_t)rc, UIMAGE_ERR_MAGIC);
	uimg[0] ^= 0xff;

	uimg[4] ^= 0x01;
	rc = uimage_parse_and_verify(uimg, sizeof(uimg) - UIMAGE_HDR_SIZE, &info);
	if (rc != UIMAGE_ERR_HCRC)
		fail("uimage bad hcrc", (uint32_t)rc, UIMAGE_ERR_HCRC);
	uimg[4] ^= 0x01;

	uimg[UIMAGE_HDR_SIZE + 10] ^= 0x80;
	rc = uimage_parse_and_verify(uimg, sizeof(uimg) - UIMAGE_HDR_SIZE, &info);
	if (rc != UIMAGE_ERR_DCRC)
		fail("uimage bad dcrc", (uint32_t)rc, UIMAGE_ERR_DCRC);
	uimg[UIMAGE_HDR_SIZE + 10] ^= 0x80;

	build_test_uimage(uimg, 0x80000000u, 0x80000000u, 2 /* ARM */, IH_COMP_LZMA,
			  vec_lzma_known, sizeof(vec_lzma_known));
	rc = uimage_parse_and_verify(uimg, sizeof(uimg) - UIMAGE_HDR_SIZE, &info);
	if (rc != UIMAGE_ERR_ARCH)
		fail("uimage bad arch", (uint32_t)rc, UIMAGE_ERR_ARCH);

	build_test_uimage(uimg, 0x83800000u, 0x83800000u, IH_ARCH_MIPS, IH_COMP_LZMA,
			  vec_lzma_known, sizeof(vec_lzma_known));
	rc = uimage_load(uimg, sizeof(uimg) - UIMAGE_HDR_SIZE,
			 0x80000000u, 0x83800000u, out, &info, &out_len);
	if (rc != UIMAGE_ERR_RANGE)
		fail("uimage range check", (uint32_t)rc, UIMAGE_ERR_RANGE);

	/* 7. MT7663 5G EEPROM DTB patching test */
	{
		static uint8_t fake_kern[0x1000];
		static uint8_t fake_eep[MT7663_EEPROM_SIZE];
		static const char tag[] = "WDR5620_5G_EEPRM";
		for (i = 0; i < sizeof(fake_kern); i++)
			fake_kern[i] = 0;
		for (i = 0; i < 16u; i++)
			fake_kern[0x800u + i] = (uint8_t)tag[i];
		for (i = 0; i < MT7663_EEPROM_SIZE; i++)
			fake_eep[i] = (uint8_t)((i * 7u + 3u) & 0xffu);
		fake_eep[0] = 0x63u;
		fake_eep[1] = 0x76u;

		rc = patch_mt7663_eeprom(fake_kern, sizeof(fake_kern), fake_eep);
		if (rc != 0x7663)
			fail("patch_mt7663_eeprom rc", (uint32_t)rc, 0x7663u);
		for (i = 0; i < MT7663_EEPROM_SIZE; i++) {
			if (fake_kern[0x800u + i] != fake_eep[i])
				fail("patch_mt7663_eeprom byte", fake_kern[0x800u + i], fake_eep[i]);
		}

		/* Negative: invalid magic should return -1 */
		fake_eep[0] = 0xffu;
		rc = patch_mt7663_eeprom(fake_kern, sizeof(fake_kern), fake_eep);
		if (rc != -1)
			fail("patch_mt7663_eeprom bad magic", (uint32_t)rc, (uint32_t)-1);
	}

	(void)expected_plain;
	print_str("ALL BOOTSTUB TESTS PASSED\n");
	return 0;
}

#ifdef __mips__
void _start(void)
{
	sys_exit(main());
}
#endif
