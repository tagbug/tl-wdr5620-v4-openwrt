#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later OR MIT
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "${SCRIPT_DIR}/env.sh"

ensure_imagebuilder
mkdir -p "${IB_DIR}/tmp"

PACK_PY="${REPO_ROOT}/tools/pack_wdr5620.py"
VMLINUX="${IB_DIR}/build_dir/target-mipsel_24kc_musl/linux-ramips_mt7620/vmlinux"
INIT_SCRIPT="${IB_DIR}/target/linux/generic/other-files/init"
LZMA_BIN="${IB_DIR}/staging_dir/host/bin/lzma"
PADJFFS2_BIN="${IB_DIR}/staging_dir/host/bin/padjffs2"
FWTOOL_BIN="${IB_DIR}/staging_dir/host/bin/fwtool"
ROOT_DIR="${IB_DIR}/build_dir/target-mipsel_24kc_musl/root-ramips"
SQFS_BIN="${IB_DIR}/build_dir/target-mipsel_24kc_musl/linux-ramips_mt7620/root.squashfs"

exec 9>"${WORK_DIR}/.build.lock"
flock 9

if [ -z "${KINC_DIR}" ]; then
	echo "ERROR: kernel dt-bindings include directory not found." >&2
	echo "Install kernel headers (kernel-devel / linux-headers) or set KINC_DIR." >&2
	exit 1
fi

# Detect kernel version and OpenWrt revision from ImageBuilder metadata
KVER="$(ls -1 "${IB_DIR}/build_dir/target-mipsel_24kc_musl/linux-ramips_mt7620/" 2>/dev/null | sed -n 's/^linux-\([0-9.]*\)$/\1/p' | head -n 1 || true)"
OWRT_REV="$(sed -n 's/^REVISION:=//p' "${IB_DIR}/include/version.mk" 2>/dev/null | head -n 1 || true)"
if [ -z "${OWRT_REV}" ]; then
	OWRT_REV="$(grep -oE 'r[0-9]+-[0-9a-f]+' "${IB_DIR}/.targetinfo" 2>/dev/null | head -n 1 || echo "unknown")"
fi
# Prepare merged FILES overlay without mutating tracked board/files/
FILES_DIR="${BOARD_DIR}/files"
if [ -n "${UPDATE_REPO:-}" ]; then
	FILES_DIR="${WORK_DIR}/files_overlay"
	rm -rf "${FILES_DIR}"
	cp -a "${BOARD_DIR}/files" "${FILES_DIR}"
	mkdir -p "${FILES_DIR}/etc"
	printf 'UPDATE_REPO="%s"\n' "${UPDATE_REPO}" > "${FILES_DIR}/etc/wdr5620-update.conf"
fi

echo "=== Building OpenWrt ${OPENWRT_VERSION} (${OWRT_REV}) for TL-WDR5620 v4 ==="

echo "=== [1/6] Build & Unit-Test MIPS32r2 LE Boot Stubs ==="
make -C "${BOOTSTUB_DIR}" clean all test

echo "=== [2/6] Compile 4M & 16M Device Tree Blobs ==="
compile_dts() {
	local dts_in="$1"
	local dtb_out="$2"
	local tmp_dts="${WORK_DIR}/$(basename "${dts_in}").pp"
	cpp -nostdinc -I"${IB_DIR}/target/linux/ramips/dts" -I"${KINC_DIR}" \
		-undef -x assembler-with-cpp "${dts_in}" "${tmp_dts}"
	dtc -I dts -O dtb -Wno-unit_address_vs_reg -Wno-avoid_unnecessary_addr_size -o "${dtb_out}" "${tmp_dts}"
}

DTB_4M="${WORK_DIR}/mt7620a_tplink_tl-wdr5620-v4.dtb"
DTB_16M="${WORK_DIR}/mt7620a_tplink_tl-wdr5620-v4-16m.dtb"
compile_dts "${BOARD_DIR}/dts/mt7620a_tplink_tl-wdr5620-v4.dts" "${DTB_4M}"
compile_dts "${BOARD_DIR}/dts/mt7620a_tplink_tl-wdr5620-v4-16m.dts" "${DTB_16M}"

echo "=== [3/6] Pack TPHEAD Chainloader ==="
rm -f "${OUT_DIR}"/*.bin "${OUT_DIR}/SHA256SUMS" "${OUT_DIR}/manifest.json"
CHAINLOADER_BIN="${OUT_DIR}/tphead-chainloader.bin"
"${PACK_PY}" chainloader \
	--stub "${BOOTSTUB_DIR}/chainloader_raw.bin" \
	--lzma-bin "${LZMA_BIN}" \
	--out "${CHAINLOADER_BIN}"

PKGS="${OPENWRT_PACKAGES:--kmod-mt76x2 kmod-mt7615e kmod-mt7663-firmware-ap kmod-rt2800-soc kmod-switch-rtl8367b swconfig luci}"

echo "=== [4/6] Build Rootfs & SquashFS with OpenWrt ${OPENWRT_VERSION} ImageBuilder ==="
P0_BIN="${WORK_DIR}/ib_out"
rm -rf "${P0_BIN}" && mkdir -p "${P0_BIN}"
make -C "${IB_DIR}" image \
	PROFILE="tplink_ec220-g5-v2" \
	PACKAGES="${PKGS}" \
	FILES="${FILES_DIR}" \
	BIN_DIR="${P0_BIN}" \
	EXTRA_IMAGE_NAME="wdr5620"

# Refresh exact kernel version from built rootfs modules directory
if [ -d "${ROOT_DIR}/lib/modules" ]; then
	KVER="$(ls -1 "${ROOT_DIR}/lib/modules" | head -n 1)"
fi
if [ -f "${ROOT_DIR}/etc/openwrt_release" ]; then
	OWRT_REV="$(sed -n "s/^DISTRIB_REVISION='\(.*\)'$/\1/p" "${ROOT_DIR}/etc/openwrt_release" | head -n 1)"
fi

echo "=== [5/6] Pack RAM Boot, 16M Opt2, and Sysupgrade Images ==="
P0_CPIO="${WORK_DIR}/p0_initrd.cpio"
P0_INITRD_UIMG="${WORK_DIR}/p0_initrd.uimage"
P0_KERNEL_UIMG="${WORK_DIR}/p0_kernel.uimage"
"${PACK_PY}" cpio --rootfs "${ROOT_DIR}" --init "${INIT_SCRIPT}" --out "${P0_CPIO}"
CPIO_SZ=$(stat -c%s "${P0_CPIO}")
INITRD_PHYS_START=$((0x01000000))
INITRD_PHYS_END=$((INITRD_PHYS_START + CPIO_SZ))

KNAME="MIPS OpenWrt Linux-${KVER:-unknown}"
"${PACK_PY}" ramdisk-uimage \
	--cpio "${P0_CPIO}" \
	--load 0x81000000 \
	--lzma-bin "${LZMA_BIN}" \
	--name "OpenWrt ${OPENWRT_VERSION} initramfs" \
	--out "${P0_INITRD_UIMG}"

"${PACK_PY}" kernel-uimage \
	--vmlinux "${VMLINUX}" \
	--dtb "${DTB_4M}" \
	--lzma-bin "${LZMA_BIN}" \
	--initrd-start "$(printf '0x%08x' "${INITRD_PHYS_START}")" \
	--initrd-end "$(printf '0x%08x' "${INITRD_PHYS_END}")" \
	--name "${KNAME}" \
	--out "${P0_KERNEL_UIMG}"

RAMBOOT_NAME="wdr5620-${OPENWRT_VERSION}-initramfs-ramboot.bin"
"${PACK_PY}" ramboot \
	--stub "${BOOTSTUB_DIR}/ramboot_stub.bin" \
	--kernel "${P0_KERNEL_UIMG}" \
	--initrd "${P0_INITRD_UIMG}" \
	--out "${OUT_DIR}/${RAMBOOT_NAME}"

P2_KERNEL_UIMG="${WORK_DIR}/p2_kernel_16m.uimage"
"${PACK_PY}" kernel-uimage \
	--vmlinux "${VMLINUX}" \
	--dtb "${DTB_16M}" \
	--lzma-bin "${LZMA_BIN}" \
	--name "${KNAME}" \
	--out "${P2_KERNEL_UIMG}"

OPT2_NAME="wdr5620-${OPENWRT_VERSION}-16m-opt2.bin"
"${PACK_PY}" opt2 \
	--chainloader "${CHAINLOADER_BIN}" \
	--kernel "${P2_KERNEL_UIMG}" \
	--rootfs "${SQFS_BIN}" \
	--padjffs2-bin "${PADJFFS2_BIN}" \
	--max-fw-size 0xFD0000 \
	--reserve-jffs2 196608 \
	--out "${OUT_DIR}/${OPT2_NAME}"

SYSUP_NAME="wdr5620-${OPENWRT_VERSION}-squashfs-sysupgrade.bin"
"${PACK_PY}" sysupgrade \
	--kernel "${P2_KERNEL_UIMG}" \
	--rootfs "${SQFS_BIN}" \
	--padjffs2-bin "${PADJFFS2_BIN}" \
	--fwtool-bin "${FWTOOL_BIN}" \
	--max-fw-size 0xFD0000 \
	--reserve-jffs2 196608 \
	--openwrt-version "${OPENWRT_VERSION}" \
	--openwrt-revision "${OWRT_REV:-unknown}" \
	--out "${OUT_DIR}/${SYSUP_NAME}"

echo "=== [6/6] Generate SHA256SUMS & Release manifest.json ==="
(cd "${OUT_DIR}" && sha256sum -- *.bin > SHA256SUMS)
python3 - <<PY
import hashlib, json
from pathlib import Path

out = Path("${OUT_DIR}")
def entry(name: str) -> dict:
    p = out / name
    return {
        "file": name,
        "size": p.stat().st_size,
        "sha256": hashlib.sha256(p.read_bytes()).hexdigest(),
    }

manifest = {
    "device": "tplink,tl-wdr5620-v4-16m",
    "openwrt_series": "${OPENWRT_SERIES}",
    "openwrt_version": "${OPENWRT_VERSION}",
    "openwrt_revision": "${OWRT_REV:-unknown}",
    "kernel_version": "${KVER:-unknown}",
    "release_tag": "v${OPENWRT_VERSION}",
    "source_commit": "${SOURCE_COMMIT:-local}",
    "sysupgrade": entry("${SYSUP_NAME}"),
    "opt2": entry("${OPT2_NAME}"),
    "ramboot": entry("${RAMBOOT_NAME}"),
    "chainloader": entry("tphead-chainloader.bin"),
}
(out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
PY

echo "=== Build Complete ==="
ls -lh "${OUT_DIR}"
cat "${OUT_DIR}/SHA256SUMS"
