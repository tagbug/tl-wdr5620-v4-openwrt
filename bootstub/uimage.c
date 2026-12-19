#include "uimage.h"
#include "crc32.h"
#include "lzma_dec.h"

static uint32_t read_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) |
	       ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) |
	       (uint32_t)p[3];
}

int uimage_parse_header(const uint8_t *hdr_ptr, size_t max_payload,
			struct uimage_info *info)
{
	uint8_t hdr_copy[UIMAGE_HDR_SIZE];
	uint32_t magic, hcrc, calc_hcrc;
	size_t i;

	magic = read_be32(hdr_ptr + 0);
	if (magic != UIMAGE_MAGIC)
		return UIMAGE_ERR_MAGIC;

	for (i = 0; i < UIMAGE_HDR_SIZE; i++)
		hdr_copy[i] = hdr_ptr[i];

	hcrc = read_be32(hdr_copy + 4);
	hdr_copy[4] = 0;
	hdr_copy[5] = 0;
	hdr_copy[6] = 0;
	hdr_copy[7] = 0;
	calc_hcrc = crc32_calc(0u, hdr_copy, UIMAGE_HDR_SIZE);
	if (calc_hcrc != hcrc)
		return UIMAGE_ERR_HCRC;

	info->size = read_be32(hdr_copy + 12);
	info->load = read_be32(hdr_copy + 16);
	info->ep   = read_be32(hdr_copy + 20);
	info->dcrc = read_be32(hdr_copy + 24);
	info->os   = hdr_copy[28];
	info->arch = hdr_copy[29];
	info->type = hdr_copy[30];
	info->comp = hdr_copy[31];

	for (i = 0; i < 32; i++)
		info->name[i] = (char)hdr_copy[32 + i];
	info->name[32] = '\0';

	if (info->arch != IH_ARCH_MIPS)
		return UIMAGE_ERR_ARCH;

	if (info->comp != IH_COMP_NONE && info->comp != IH_COMP_LZMA)
		return UIMAGE_ERR_COMP;

	if (info->size == 0u || info->size > max_payload)
		return UIMAGE_ERR_RANGE;

	return UIMAGE_OK;
}

int uimage_parse_and_verify(const uint8_t *hdr_ptr, size_t max_payload,
			    struct uimage_info *info)
{
	uint32_t calc_dcrc;
	int rc;

	rc = uimage_parse_header(hdr_ptr, max_payload, info);
	if (rc != UIMAGE_OK)
		return rc;

	calc_dcrc = crc32_calc(0u, hdr_ptr + UIMAGE_HDR_SIZE, info->size);
	if (calc_dcrc != info->dcrc)
		return UIMAGE_ERR_DCRC;

	return UIMAGE_OK;
}

int uimage_load(const uint8_t *img_ptr, size_t max_payload,
		uint32_t ram_lo, uint32_t ram_hi,
		void *dst_override, struct uimage_info *info,
		size_t *out_len)
{
	int rc;
	uint8_t *dst;
	size_t dst_cap;
	const uint8_t *payload;

	rc = uimage_parse_and_verify(img_ptr, max_payload, info);
	if (rc != UIMAGE_OK)
		return rc;

	if (info->load < ram_lo || info->load >= ram_hi)
		return UIMAGE_ERR_RANGE;

	dst_cap = (size_t)(ram_hi - info->load);
	dst = dst_override ? (uint8_t *)dst_override : (uint8_t *)(uintptr_t)info->load;
	payload = img_ptr + UIMAGE_HDR_SIZE;

	if (info->comp == IH_COMP_NONE) {
		size_t i;
		if (info->size > dst_cap)
			return UIMAGE_ERR_RANGE;
		for (i = 0; i < info->size; i++)
			dst[i] = payload[i];
		*out_len = info->size;
		return UIMAGE_OK;
	}

	if (lzma_alone_decompress(payload, info->size, dst, dst_cap, out_len) != LZMA_OK)
		return UIMAGE_ERR_DECOMP;

	return UIMAGE_OK;
}

int patch_mt7663_eeprom(uint8_t *kbuf, size_t klen, const uint8_t *flash_5g_eeprom)
{
	static const uint8_t sentinel[16] = {
		'W', 'D', 'R', '5', '6', '2', '0', '_',
		'5', 'G', '_', 'E', 'E', 'P', 'R', 'M'
	};
	uint16_t magic;
	size_t scan_lo, pos, i;

	if (klen < MT7663_EEPROM_SIZE)
		return 0;

	magic = (uint16_t)flash_5g_eeprom[0] | ((uint16_t)flash_5g_eeprom[1] << 8);
	if (magic != 0x7663u && magic != 0x7613u)
		return -1;

	scan_lo = (klen > 0x20000u) ? (klen - 0x20000u) : 0u;
	pos = (klen - MT7663_EEPROM_SIZE) & ~3u;
	for (;;) {
		int match = 1;
		for (i = 0; i < 16u; i++) {
			if (kbuf[pos + i] != sentinel[i]) {
				match = 0;
				break;
			}
		}
		if (match) {
			for (i = 0; i < MT7663_EEPROM_SIZE; i++)
				kbuf[pos + i] = flash_5g_eeprom[i];
			return (int)magic;
		}
		if (pos < scan_lo + 4u)
			break;
		pos -= 4u;
	}
	return 0;
}
