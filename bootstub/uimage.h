#ifndef WDR5620_UIMAGE_H
#define WDR5620_UIMAGE_H

#include <stddef.h>
#include <stdint.h>

#define UIMAGE_MAGIC		0x27051956u
#define UIMAGE_HDR_SIZE		64u

#define IH_ARCH_MIPS		5u
#define IH_TYPE_KERNEL		2u
#define IH_TYPE_RAMDISK		3u
#define IH_COMP_NONE		0u
#define IH_COMP_LZMA		3u

#define UIMAGE_OK		0
#define UIMAGE_ERR_MAGIC	1
#define UIMAGE_ERR_HCRC		2
#define UIMAGE_ERR_ARCH		3
#define UIMAGE_ERR_COMP		4
#define UIMAGE_ERR_RANGE	5
#define UIMAGE_ERR_DCRC		6
#define UIMAGE_ERR_DECOMP	7

struct uimage_info {
	uint32_t size;
	uint32_t load;
	uint32_t ep;
	uint32_t dcrc;
	uint8_t os;
	uint8_t arch;
	uint8_t type;
	uint8_t comp;
	char name[33];
};

int uimage_parse_header(const uint8_t *hdr_ptr, size_t max_payload,
			struct uimage_info *info);

int uimage_parse_and_verify(const uint8_t *hdr_ptr, size_t max_payload,
			    struct uimage_info *info);

int uimage_load(const uint8_t *img_ptr, size_t max_payload,
		uint32_t ram_lo, uint32_t ram_hi,
		void *dst_override, struct uimage_info *info,
		size_t *out_len);

#define MT7663_EEPROM_SIZE	0x600u

/*
 * Locate the 0x600-byte "WDR5620_5G_EEPRM" placeholder inside the appended DTB
 * at the tail of [kbuf, kbuf + klen) and copy 0x600 bytes from flash_5g_eeprom
 * if its LE16 chip magic is 0x7663 or 0x7613.
 * Returns the patched magic (>0) on success, 0 if placeholder absent, <0 on bad magic.
 */
int patch_mt7663_eeprom(uint8_t *kbuf, size_t klen, const uint8_t *flash_5g_eeprom);

#endif
