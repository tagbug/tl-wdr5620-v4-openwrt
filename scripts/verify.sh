#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later OR MIT
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "${SCRIPT_DIR}/env.sh"

PACK_PY="${REPO_ROOT}/tools/pack_wdr5620.py"
PATCH_FILE="${REPO_ROOT}/patches/0001-ramips-mt7620-add-tplink-tl-wdr5620-v4.patch"
V_DIR="${WORK_DIR}/verify_tmp"
rm -rf "${V_DIR}"
mkdir -p "${V_DIR}"
trap 'rm -rf "${V_DIR}"' EXIT

echo "=== [1/6] Verify Bootstub Tests & ELF Properties ==="
make -C "${BOOTSTUB_DIR}" test
for elf in ramboot_stub.elf chainloader_raw.elf; do
	entry=$(readelf -h "${BOOTSTUB_DIR}/${elf}" | awk '/Entry point address:/ {print $4}')
	if [ "${entry}" != "0x80008000" ]; then
		echo "FAIL: ${elf} entry ${entry} != 0x80008000" >&2
		exit 1
	fi
	if readelf -r "${BOOTSTUB_DIR}/${elf}" 2>/dev/null | grep -q "R_MIPS"; then
		echo "FAIL: ${elf} contains unexpected relocations" >&2
		exit 1
	fi
	echo "  [OK] ${elf}: entry=${entry}, zero relocations"
done

echo "=== [2/6] Verify DTS -> DTB Compilation (0 warnings) & Nodes ==="
for dts in mt7620a_tplink_tl-wdr5620-v4.dts mt7620a_tplink_tl-wdr5620-v4-16m.dts; do
	pp="${V_DIR}/${dts}.pp"
	dtb="${V_DIR}/${dts%.dts}.dtb"
	decompiled="${V_DIR}/${dts%.dts}.dec.dts"
	cpp -nostdinc -I"${IB_DIR}/target/linux/ramips/dts" -I"${KINC_DIR}" \
		-undef -x assembler-with-cpp "${BOARD_DIR}/dts/${dts}" "${pp}"
	dtc_err=$("${SHELL:-bash}" -c "dtc -I dts -O dtb -Wno-unit_address_vs_reg -Wno-avoid_unnecessary_addr_size -o '${dtb}' '${pp}' 2>&1" || true)
	if [ ! -f "${dtb}" ] || [ -n "${dtc_err}" ]; then
		echo "FAIL: dtc warning/error for ${dts}: ${dtc_err}" >&2
		exit 1
	fi
	dtc -I dtb -O dts -o "${decompiled}" "${dtb}" 2>/dev/null
	for pat in 'bootargs = "console=ttyS0,57600"' 'compatible = "realtek,rtl8367b"' 'phy-id = <0x1d>' 'compatible = "denx,uimage"' 'label = "profile-radio"' 'reg = <0xa00 0x600>' 'reg = <0x800 0x200>' 'mediatek,eeprom-data'; do
		if ! grep -q "${pat}" "${decompiled}"; then
			echo "FAIL: ${dts} missing expected DTB property: ${pat}" >&2
			exit 1
		fi
	done
	echo "  [OK] ${dts} -> $(stat -c%s "${dtb}") B (0 dtc warnings, nodes verified)"
done

echo "=== [3/6] Verify Clean-Room TPHEAD Chainloader ==="
CHAIN="${OUT_DIR}/tphead-chainloader.bin"
"${PACK_PY}" inspect --kind chainloader --image "${CHAIN}"
python3 - <<PY
from pathlib import Path
import struct
b = Path("${CHAIN}").read_bytes()
assert len(b) == 0x8000, len(b)
assert struct.unpack_from(">I", b, 0x04)[0] == 0x55AA9DD1
assert struct.unpack_from(">I", b, 0x18)[0] == 0x80008000
assert struct.unpack_from(">I", b, 0x1C)[0] == 0x80008000
lz = struct.unpack_from(">I", b, 0x5C)[0]
pad = b[0x200 + lz:]
assert pad == b"\xff" * len(pad), "non-0xFF padding in chainloader"
print(f"  [OK] clean-room chainloader padded cleanly with {len(pad)} B of 0xFF")
PY

echo "=== [4/6] Verify Initramfs Ramboot Image ==="
RAMBOOT="${OUT_DIR}/wdr5620-24.10-initramfs-ramboot.bin"
"${PACK_PY}" inspect --kind ramboot --image "${RAMBOOT}"
python3 - <<PY
from pathlib import Path
import lzma, struct, subprocess
ram = Path("${RAMBOOT}").read_bytes()
stub = Path("${BOOTSTUB_DIR}/ramboot_stub.bin").read_bytes()
assert ram[:len(stub)] == stub, "ramboot entry stub mismatch"
off = len(stub)
ksize = struct.unpack_from(">I", ram, off + 12)[0]
kraw = lzma.decompress(ram[off + 64 : off + 64 + ksize])
fdt_off = kraw.rfind(b"\xd0\x0d\xfe\xed")
assert fdt_off > 0x800000
dtb_p = Path("${V_DIR}/p0_appended.dtb")
dtb_p.write_bytes(kraw[fdt_off:])
istart = int(subprocess.check_output(["fdtget", "-t", "x", str(dtb_p), "/chosen", "linux,initrd-start"]).strip(), 16)
iend = int(subprocess.check_output(["fdtget", "-t", "x", str(dtb_p), "/chosen", "linux,initrd-end"]).strip(), 16)
roff = off + ((64 + ksize + 3) & ~3)
rsize = struct.unpack_from(">I", ram, roff + 12)[0]
cpio_raw = lzma.decompress(ram[roff + 64 : roff + 64 + rsize])
assert iend - istart == len(cpio_raw), f"initrd len mismatch: {iend - istart} != {len(cpio_raw)}"
cpio_p = Path("${V_DIR}/p0.cpio")
cpio_p.write_bytes(cpio_raw)
listing = subprocess.check_output(["cpio", "-it"], stdin=cpio_p.open("rb"), stderr=subprocess.DEVNULL, text=True)
for need in [
    "init", "dev/console", "dev/null",
    "etc/board.d/03_tl-wdr5620-v4",
    "etc/sysctl.d/99-wdr5620-mem.conf",
    "etc/uci-defaults/99-wdr5620-boot-opt",
    "lib/firmware/mediatek/mt7663_n9_rebb.bin",
    "lib/modules/6.6.73/mt7615e.ko",
    "lib/modules/6.6.73/rt2800soc.ko",
    "lib/modules/6.6.73/rtl8367b.ko",
    "sbin/swconfig", "www/cgi-bin/luci",
]:
    assert need in listing.splitlines(), f"missing {need} in initrd cpio"
print(f"  [OK] initrd phys=0x{istart:08x}..0x{iend:08x} ({len(cpio_raw)} B), critical files verified")
PY

echo "=== [5/6] Verify 16 MiB Flash Payload ==="
OPT2_16M="${OUT_DIR}/wdr5620-24.10-16m-opt2.bin"
"${PACK_PY}" inspect --kind opt2 --image "${OPT2_16M}"
python3 - <<PY
from pathlib import Path
import struct, subprocess
opt2 = Path("${OPT2_16M}").read_bytes()
ksize = struct.unpack_from(">I", opt2, 0x8000 + 12)[0]
sq_off = 0x8000 + 64 + ksize
sq_p = Path("${V_DIR}/p2.squashfs")
sq_p.write_bytes(opt2[sq_off:])
unsquash = "${IB_DIR}/staging_dir/host/bin/unsquashfs4"
lst = subprocess.check_output([unsquash, "-l", str(sq_p)], text=True)
for need in [
    "etc/board.d/03_tl-wdr5620-v4",
    "etc/sysctl.d/99-wdr5620-mem.conf",
    "etc/uci-defaults/99-wdr5620-boot-opt",
    "lib/firmware/mediatek/mt7663_n9_rebb.bin",
    "lib/modules/6.6.73/mt7615e.ko",
    "lib/modules/6.6.73/rt2800soc.ko",
    "lib/modules/6.6.73/rtl8367b.ko",
    "sbin/swconfig", "www/cgi-bin/luci",
]:
    assert any(line.endswith(need) for line in lst.splitlines()), f"missing {need} in 16M SquashFS"
print("  [OK] 16M SquashFS contents verified")
PY

echo "=== [6/6] Verify Upstream OpenWrt Patch Clean Apply ==="
PATCH_CHK="${V_DIR}/patch_chk"
for rf in target/linux/ramips/image/mt7620.mk target/linux/ramips/mt7620/base-files/etc/board.d/01_leds target/linux/ramips/mt7620/base-files/etc/board.d/02_network; do
	mkdir -p "${PATCH_CHK}/$(dirname "${rf}")"
	cp "${IB_DIR}/${rf}" "${PATCH_CHK}/${rf}"
done
mkdir -p "${PATCH_CHK}/target/linux/ramips/dts"
patch -p1 --dry-run -d "${PATCH_CHK}" -i "${PATCH_FILE}"
echo "=== ALL VERIFICATION GATES PASSED ==="
