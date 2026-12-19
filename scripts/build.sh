#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later OR MIT
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "${SCRIPT_DIR}/env.sh"

ensure_imagebuilder

PACK_PY="${REPO_ROOT}/tools/pack_wdr5620.py"
VMLINUX="${IB_DIR}/build_dir/target-mipsel_24kc_musl/linux-ramips_mt7620/vmlinux"
INIT_SCRIPT="${IB_DIR}/target/linux/generic/other-files/init"
LZMA_BIN="${IB_DIR}/staging_dir/host/bin/lzma"
PADJFFS2_BIN="${IB_DIR}/staging_dir/host/bin/padjffs2"
ROOT_DIR="${IB_DIR}/build_dir/target-mipsel_24kc_musl/root-ramips"
SQFS_BIN="${IB_DIR}/build_dir/target-mipsel_24kc_musl/linux-ramips_mt7620/root.squashfs"

exec 9>"${WORK_DIR}/.build.lock"
flock 9

if [ -z "${KINC_DIR}" ]; then
	echo "ERROR: kernel dt-bindings include directory not found." >&2
	echo "Install kernel headers (kernel-devel / linux-headers) or set KINC_DIR." >&2
	exit 1
fi

echo "=== [1/5] Build & Unit-Test MIPS32r2 LE Boot Stubs ==="
make -C "${BOOTSTUB_DIR}" clean all test

echo "=== [2/5] Compile 4M & 16M Device Tree Blobs ==="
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

echo "=== [3/5] Pack Clean-Room TPHEAD Chainloader ==="
CHAINLOADER_BIN="${OUT_DIR}/tphead-chainloader.bin"
"${PACK_PY}" chainloader \
	--stub "${BOOTSTUB_DIR}/chainloader_raw.bin" \
	--lzma-bin "${LZMA_BIN}" \
	--out "${CHAINLOADER_BIN}"

PKGS="${OPENWRT_PACKAGES:--kmod-mt76x2 kmod-mt7615e kmod-mt7663-firmware-ap kmod-rt2800-soc kmod-switch-rtl8367b swconfig luci}"

echo "=== [4/5] Build Initramfs Ramboot Image (U-Boot Option 1) ==="
P0_BIN="${WORK_DIR}/ib_p0"
rm -rf "${P0_BIN}" && mkdir -p "${P0_BIN}"
make -C "${IB_DIR}" image \
	PROFILE="tplink_ec220-g5-v2" \
	PACKAGES="${PKGS}" \
	FILES="${BOARD_DIR}/files" \
	BIN_DIR="${P0_BIN}" \
	EXTRA_IMAGE_NAME="p0"

P0_CPIO="${WORK_DIR}/p0_initrd.cpio"
P0_INITRD_UIMG="${WORK_DIR}/p0_initrd.uimage"
P0_KERNEL_UIMG="${WORK_DIR}/p0_kernel.uimage"
"${PACK_PY}" cpio --rootfs "${ROOT_DIR}" --init "${INIT_SCRIPT}" --out "${P0_CPIO}"
CPIO_SZ=$(stat -c%s "${P0_CPIO}")
INITRD_PHYS_START=$((0x01000000))
INITRD_PHYS_END=$((INITRD_PHYS_START + CPIO_SZ))

"${PACK_PY}" ramdisk-uimage \
	--cpio "${P0_CPIO}" \
	--load 0x81000000 \
	--lzma-bin "${LZMA_BIN}" \
	--out "${P0_INITRD_UIMG}"

"${PACK_PY}" kernel-uimage \
	--vmlinux "${VMLINUX}" \
	--dtb "${DTB_4M}" \
	--lzma-bin "${LZMA_BIN}" \
	--initrd-start "$(printf '0x%08x' "${INITRD_PHYS_START}")" \
	--initrd-end "$(printf '0x%08x' "${INITRD_PHYS_END}")" \
	--out "${P0_KERNEL_UIMG}"

"${PACK_PY}" ramboot \
	--stub "${BOOTSTUB_DIR}/ramboot_stub.bin" \
	--kernel "${P0_KERNEL_UIMG}" \
	--initrd "${P0_INITRD_UIMG}" \
	--out "${OUT_DIR}/wdr5620-24.10-initramfs-ramboot.bin"

echo "=== [5/5] Build 16 MiB Persistent Flash Images ==="
P2_KERNEL_UIMG="${WORK_DIR}/p2_kernel_16m.uimage"
"${PACK_PY}" kernel-uimage \
	--vmlinux "${VMLINUX}" \
	--dtb "${DTB_16M}" \
	--lzma-bin "${LZMA_BIN}" \
	--out "${P2_KERNEL_UIMG}"

"${PACK_PY}" opt2 \
	--chainloader "${CHAINLOADER_BIN}" \
	--kernel "${P2_KERNEL_UIMG}" \
	--rootfs "${SQFS_BIN}" \
	--padjffs2-bin "${PADJFFS2_BIN}" \
	--max-fw-size 0xFD0000 \
	--reserve-jffs2 196608 \
	--out "${OUT_DIR}/wdr5620-24.10-16m-opt2.bin"

echo "=== Build Complete ==="
ls -lh "${OUT_DIR}"
