#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later OR MIT
# Portable build environment for TP-Link TL-WDR5620 v4 OpenWrt 24.10.0.

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
export REPO_ROOT
export BOARD_DIR="${REPO_ROOT}/board"
export BOOTSTUB_DIR="${REPO_ROOT}/bootstub"
export WORK_DIR="${WORK_DIR:-${REPO_ROOT}/work}"
export OUT_DIR="${OUT_DIR:-${REPO_ROOT}/out}"
export DL_DIR="${DL_DIR:-${REPO_ROOT}/dl}"

export OPENWRT_VERSION="${OPENWRT_VERSION:-24.10.0}"
export OPENWRT_MIRROR="${OPENWRT_MIRROR:-https://downloads.openwrt.org}"
IB_NAME="openwrt-imagebuilder-${OPENWRT_VERSION}-ramips-mt7620.Linux-x86_64"
export IB_URL="${OPENWRT_MIRROR}/releases/${OPENWRT_VERSION}/targets/ramips/mt7620/${IB_NAME}.tar.zst"
export IB_DIR="${OPENWRT_IB_DIR:-${WORK_DIR}/${IB_NAME}}"

mkdir -p "${DL_DIR}" "${WORK_DIR}/tmp" "${OUT_DIR}"

export LC_ALL=C
export TMPDIR="${WORK_DIR}/tmp"

# Locate kernel dt-bindings headers for DTS preprocessing
KINC_DIR="${KINC_DIR:-}"
if [ -z "${KINC_DIR}" ]; then
	for cand in "${BOARD_DIR}/dts/include" /usr/src/kernels/*/include /usr/src/linux-headers-*/include /usr/include; do
		if [ -f "${cand}/dt-bindings/gpio/gpio.h" ] && [ -f "${cand}/dt-bindings/leds/common.h" ]; then
			KINC_DIR="${cand}"
			break
		fi
	done
fi
export KINC_DIR

ensure_imagebuilder() {
	if [ -f "${IB_DIR}/Makefile" ]; then
		return 0
	fi
	local archive="${DL_DIR}/${IB_NAME}.tar.zst"
	if [ ! -f "${archive}" ]; then
		echo "Downloading OpenWrt ${OPENWRT_VERSION} ImageBuilder from ${IB_URL} ..."
		curl -fL --retry 3 -o "${archive}.part" "${IB_URL}"
		mv "${archive}.part" "${archive}"
	fi
	echo "Extracting ${archive} into ${WORK_DIR} ..."
	tar --zstd -xf "${archive}" -C "${WORK_DIR}"
}
