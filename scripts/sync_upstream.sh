#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later OR MIT
# Check (or bump) the pinned OpenWrt point release in versions.sh.
#
# Usage:
#   ./scripts/sync_upstream.sh --check
#   ./scripts/sync_upstream.sh --bump

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERS="${HERE}/versions.sh"
# shellcheck source=../versions.sh
source "${VERS}"

MODE="${1:---check}"
SERIES="${OPENWRT_SERIES}"
CUR_VER="${OPENWRT_VERSION}"
MIRROR="${OPENWRT_MIRROR:-https://downloads.openwrt.org}"

index_html="$(curl -fsSL --retry 3 --connect-timeout 10 --max-time 30 "${MIRROR}/releases/")"

latest_in_series="$(
	printf '%s\n' "${index_html}" \
		| grep -oE "href=\"${SERIES//./\\.}\\.[0-9]+/\"" \
		| sed -E 's/^href="([^"]+)\/"$/\1/' \
		| sort -Vu \
		| tail -n 1
)"

if [ -z "${latest_in_series}" ]; then
	echo "ERROR: could not determine latest OpenWrt ${SERIES}.x release from ${MIRROR}/releases/" >&2
	exit 1
fi

# Advisory check for newer major stable series (do not auto-bump across ABI breaks)
latest_any="$(
	printf '%s\n' "${index_html}" \
		| grep -oE 'href="[0-9]+\.[0-9]+\.[0-9]+/"' \
		| sed -E 's/^href="([^"]+)\/"$/\1/' \
		| sort -Vu \
		| tail -n 1
)"

HAS_UPDATES=false
if [ "${latest_in_series}" != "${CUR_VER}" ]; then
	HAS_UPDATES=true
	echo "OpenWrt ${SERIES}.x update available: ${CUR_VER} -> ${latest_in_series}"
else
	echo "OpenWrt ${SERIES}.x is up to date: ${CUR_VER}"
fi

if [ -n "${latest_any}" ] && [ "${latest_any%.*}" != "${SERIES}" ]; then
	echo "Advisory: newer OpenWrt series available: ${latest_any} (manual migration required)"
fi

if [ -n "${GITHUB_OUTPUT:-}" ]; then
	{
		echo "has_updates=${HAS_UPDATES}"
		echo "current_version=${CUR_VER}"
		echo "latest_version=${latest_in_series}"
		echo "latest_series_release=${latest_any}"
	} >> "${GITHUB_OUTPUT}"
fi

if [ "${MODE}" = "--check" ]; then
	exit 0
fi

if [ "${MODE}" = "--bump" ]; then
	if [ "${HAS_UPDATES}" = "true" ]; then
		sed -i "s/^OPENWRT_VERSION=.*/OPENWRT_VERSION=${latest_in_series}/" "${VERS}"
		echo "Updated ${VERS}: ${CUR_VER} -> ${latest_in_series}"
	else
		echo "No change needed in ${VERS}"
	fi
	exit 0
fi

echo "Usage: $0 [--check|--bump]" >&2
exit 2
