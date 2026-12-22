#!/usr/bin/env python3
"""
Packer and verifier for TP-Link TL-WDR5620 v4 OpenWrt images.

Supports:
  - chainloader: wraps chainloader_raw.bin in 0x200 TPHEAD + LZMA (0x8000 B total, 0xFF-padded)
  - cpio: deterministic SVR4 newc (070701) initramfs archive from OpenWrt rootfs
  - kernel-uimage: OpenWrt vmlinux + compiled DTB (+ optional fdtput initrd bounds) -> LZMA uImage
  - ramdisk-uimage: LZMA uImage (IH_TYPE_RAMDISK) for ramboot initramfs cpio
  - ramboot: ramboot_stub.bin + kernel uImage + optional initrd uImage (RAM boot)
  - opt2: tphead-chainloader + kernel uImage + SquashFS (+ optional padjffs2 64k)
  - sysupgrade: kernel uImage + SquashFS + padjffs2 64k + fwtool metadata
  - inspect: offline validation of headers, CRCs, LZMA streams, metadata, and size bounds
"""

from __future__ import annotations

import argparse
import json
import lzma
import os
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path
from typing import Dict, List, Optional, Tuple

UIMAGE_MAGIC = 0x27051956
UIMAGE_HDR_LEN = 64
TPHEAD_MAGIC = 0x55AA9DD1
TPHEAD_LEN = 0x200
CHAINLOADER_PART_LEN = 0x8000
CHAINLOADER_RAW_PAD = 0x20000  # 128 KiB to evict 32 KiB D-cache during U-Boot Option 3 LZMA
CHAINLOADER_LOAD = 0x80008000
KERNEL_LOAD = 0x80000000
RAMBOOT_STUB_BASE = 0x80008000
RAMBOOT_RELOC_BASE = 0x83800000
FLASH_SYSUPGRADE_OFF = 0x028000
FLASH_FIRMWARE_OFF = 0x030000
ERASE_BLOCK_SIZE = 0x10000
FLASH_4M_SIZE = 0x400000
FLASH_16M_SIZE = 0x1000000
DEFAULT_JFFS2_RESERVE = 3 * ERASE_BLOCK_SIZE  # 192 KiB minimum overlay

IH_OS_LINUX = 5
IH_ARCH_MIPS = 5
IH_TYPE_KERNEL = 2
IH_TYPE_RAMDISK = 3
IH_COMP_NONE = 0
IH_COMP_LZMA = 3

LZMA_UBOOT_FILTERS = [{"id": lzma.FILTER_LZMA1, "dict_size": 0x800000, "lc": 3, "lp": 0, "pb": 2}]
LZMA_KERNEL_FILTERS = [{"id": lzma.FILTER_LZMA1, "dict_size": 0x400000, "lc": 1, "lp": 2, "pb": 2}]


def crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def align_up(value: int, align: int) -> int:
    return (value + align - 1) & ~(align - 1)


def parse_int(val: str) -> int:
    return int(val, 0)


def lzma_alone_compress(data: bytes, uboot_style: bool = False, lzma_bin: Optional[str] = None) -> bytes:
    """Compress buffer into LZMA_ALONE format with an explicit uncompressed size."""
    if lzma_bin:
        with tempfile.TemporaryDirectory(prefix="wdr5620_lzma_") as tmp:
            src_p = Path(tmp) / "in.bin"
            dst_p = Path(tmp) / "out.lzma"
            src_p.write_bytes(data)
            if uboot_style:
                cmd = [lzma_bin, "e", str(src_p), str(dst_p), "-lc3", "-lp0", "-pb2", "-d23"]
            else:
                cmd = [lzma_bin, "e", str(src_p), "-lc1", "-lp2", "-pb2", str(dst_p)]
            subprocess.run(
                cmd,
                check=True,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            comp = dst_p.read_bytes()
        # OpenWrt's lzma tool writes real uncompressed size already; validate length header
        if len(comp) >= 13:
            hdr_sz = struct.unpack("<Q", comp[5:13])[0]
            if hdr_sz == len(data):
                return comp
            return comp[:5] + struct.pack("<Q", len(data)) + comp[13:]

    filters = LZMA_UBOOT_FILTERS if uboot_style else LZMA_KERNEL_FILTERS
    comp = lzma.compress(data, format=lzma.FORMAT_ALONE, filters=filters)
    if uboot_style:
        # Match stock TP-Link U-Boot style: props=0x5d, dict=0x800000, real size
        return bytes([0x5D]) + struct.pack("<IQ", 0x800000, len(data)) + comp[13:]
    return comp[:5] + struct.pack("<Q", len(data)) + comp[13:]


def build_uimage(
    payload: bytes,
    load: int,
    ep: int,
    img_type: int = IH_TYPE_KERNEL,
    comp: int = IH_COMP_LZMA,
    name: bytes = b"MIPS OpenWrt Linux-6.6.73",
    timestamp: int = 0,
) -> bytes:
    """Wrap payload in a 64-byte legacy U-Boot uImage header."""
    hdr = bytearray(UIMAGE_HDR_LEN)
    struct.pack_into(
        ">IIIIIII4B",
        hdr,
        0,
        UIMAGE_MAGIC,
        0,
        timestamp,
        len(payload),
        load,
        ep,
        crc32(payload),
        IH_OS_LINUX,
        IH_ARCH_MIPS,
        img_type,
        comp,
    )
    short_name = name[:32]
    hdr[32 : 32 + len(short_name)] = short_name
    struct.pack_into(">I", hdr, 4, crc32(bytes(hdr)))
    return bytes(hdr) + payload


def parse_uimage(buf: bytes, offset: int = 0) -> Dict[str, object]:
    """Parse and cryptographically verify (CRC32) a uImage at buf[offset:]."""
    if offset + UIMAGE_HDR_LEN > len(buf):
        raise ValueError(f"uImage header truncated at offset 0x{offset:x}")
    hdr = buf[offset : offset + UIMAGE_HDR_LEN]
    magic, hcrc, tstamp, size, load, ep, dcrc, ih_os, ih_arch, ih_type, ih_comp = struct.unpack(
        ">IIIIIII4B", hdr[:32]
    )
    if magic != UIMAGE_MAGIC:
        raise ValueError(f"Bad uImage magic 0x{magic:08x} at 0x{offset:x}")
    chk_hdr = bytearray(hdr)
    chk_hdr[4:8] = b"\x00\x00\x00\x00"
    calc_hcrc = crc32(bytes(chk_hdr))
    if calc_hcrc != hcrc:
        raise ValueError(f"uImage hcrc mismatch at 0x{offset:x}: got 0x{hcrc:08x}, calc 0x{calc_hcrc:08x}")
    end = offset + UIMAGE_HDR_LEN + size
    if end > len(buf):
        raise ValueError(f"uImage payload truncated at 0x{offset:x}: need {end}, have {len(buf)}")
    payload = buf[offset + UIMAGE_HDR_LEN : end]
    calc_dcrc = crc32(payload)
    if calc_dcrc != dcrc:
        raise ValueError(f"uImage dcrc mismatch at 0x{offset:x}: got 0x{dcrc:08x}, calc 0x{calc_dcrc:08x}")
    name = hdr[32:64].split(b"\x00", 1)[0].decode("ascii", errors="replace")
    return {
        "offset": offset,
        "hcrc": hcrc,
        "tstamp": tstamp,
        "size": size,
        "load": load,
        "ep": ep,
        "dcrc": dcrc,
        "os": ih_os,
        "arch": ih_arch,
        "type": ih_type,
        "comp": ih_comp,
        "name": name,
        "payload": payload,
        "total_len": UIMAGE_HDR_LEN + size,
    }


def _cpio_entry(
    name: str,
    mode: int,
    data: bytes = b"",
    ino: int = 1,
    nlink: int = 1,
    rdev_maj: int = 0,
    rdev_min: int = 0,
) -> bytes:
    name_bytes = name.encode("utf-8") + b"\x00"
    hdr = (
        f"070701"
        f"{ino:08x}{mode:08x}{0:08x}{0:08x}{nlink:08x}{0:08x}"
        f"{len(data):08x}{0:08x}{0:08x}{rdev_maj:08x}{rdev_min:08x}"
        f"{len(name_bytes):08x}{0:08x}"
    ).encode("ascii")
    assert len(hdr) == 110
    head = hdr + name_bytes
    head_pad = (-len(head)) & 3
    data_pad = (-len(data)) & 3
    return head + (b"\x00" * head_pad) + data + (b"\x00" * data_pad)


def build_cpio_newc(rootfs_dir: Path, init_script: Optional[Path] = None) -> bytes:
    """Create a deterministic uncompressed SVR4 newc cpio archive from rootfs_dir."""
    records: List[Tuple[str, os.stat_result, Optional[bytes]]] = []
    hardlink_groups: Dict[Tuple[int, int], List[int]] = {}
    has_dev_console = False
    has_dev_null = False
    has_init = False

    for cur, dirs, files in os.walk(rootfs_dir, followlinks=False):
        dirs.sort()
        files.sort()
        rel_cur = Path(cur).relative_to(rootfs_dir)
        entries = [(d, True) for d in dirs] + [(f, False) for f in files]
        entries.sort(key=lambda x: x[0])

        for entry_name, is_dir in entries:
            full = Path(cur) / entry_name
            rel = (rel_cur / entry_name).as_posix()
            if rel == ".":
                continue
            if rel == "dev/console":
                has_dev_console = True
            elif rel == "dev/null":
                has_dev_null = True
            elif rel == "init":
                has_init = True

            st = full.lstat()
            payload: Optional[bytes] = None
            if stat.S_ISLNK(st.st_mode):
                payload = os.readlink(full).encode("utf-8")
            elif stat.S_ISREG(st.st_mode):
                idx = len(records)
                key = (st.st_dev, st.st_ino)
                hardlink_groups.setdefault(key, []).append(idx)
                payload = full.read_bytes()
            elif not stat.S_ISDIR(st.st_mode) and not stat.S_ISCHR(st.st_mode) and not stat.S_ISBLK(st.st_mode):
                continue

            records.append((rel, st, payload))

    out = bytearray()
    next_ino = 1
    ino_map: Dict[Tuple[int, int], int] = {}

    # Emit synthetic /dev/console and /dev/null if missing (non-root ImageBuilder output lacks dev nodes)
    def ensure_synthetic_dev(rel: str, mode: int, maj: int, mn: int) -> None:
        nonlocal next_ino
        out.extend(_cpio_entry(rel, mode, b"", ino=next_ino, nlink=1, rdev_maj=maj, rdev_min=mn))
        next_ino += 1

    # Emit regular/dir/symlink records, deferring hardlink payload to last occurrence
    last_hardlink_idx = {key: idxs[-1] for key, idxs in hardlink_groups.items()}
    for idx, (rel, st, payload) in enumerate(records):
        if stat.S_ISREG(st.st_mode):
            key = (st.st_dev, st.st_ino)
            if key not in ino_map:
                ino_map[key] = next_ino
                next_ino += 1
            ino = ino_map[key]
            nlink = len(hardlink_groups[key])
            data = payload if (idx == last_hardlink_idx[key] and payload is not None) else b""
            out.extend(_cpio_entry(rel, st.st_mode, data, ino=ino, nlink=nlink))
        elif stat.S_ISLNK(st.st_mode):
            out.extend(_cpio_entry(rel, st.st_mode, payload or b"", ino=next_ino, nlink=1))
            next_ino += 1
        elif stat.S_ISDIR(st.st_mode):
            out.extend(_cpio_entry(rel, st.st_mode, b"", ino=next_ino, nlink=2))
            next_ino += 1
        elif stat.S_ISCHR(st.st_mode) or stat.S_ISBLK(st.st_mode):
            out.extend(
                _cpio_entry(
                    rel,
                    st.st_mode,
                    b"",
                    ino=next_ino,
                    nlink=1,
                    rdev_maj=os.major(st.st_rdev),
                    rdev_min=os.minor(st.st_rdev),
                )
            )
            next_ino += 1

        if rel == "dev":
            if not has_dev_console:
                ensure_synthetic_dev("dev/console", stat.S_IFCHR | 0o600, 5, 1)
                has_dev_console = True
            if not has_dev_null:
                ensure_synthetic_dev("dev/null", stat.S_IFCHR | 0o666, 1, 3)
                has_dev_null = True

    if not has_dev_console:
        ensure_synthetic_dev("dev/console", stat.S_IFCHR | 0o600, 5, 1)
    if not has_dev_null:
        ensure_synthetic_dev("dev/null", stat.S_IFCHR | 0o666, 1, 3)

    if not has_init and init_script is not None:
        out.extend(_cpio_entry("init", stat.S_IFREG | 0o755, init_script.read_bytes(), ino=next_ino, nlink=1))
        next_ino += 1

    out.extend(_cpio_entry("TRAILER!!!", 0, b"", ino=0, nlink=1))
    pad = align_up(len(out), 4096) - len(out)
    out.extend(b"\x00" * pad)
    return bytes(out)


def build_chainloader(raw_stub: bytes, fw_size: int = 0, lzma_bin: Optional[str] = None) -> bytes:
    """Wrap Mode B chainloader stub into a clean-room 0x8000-byte TPHEAD + LZMA block."""
    if len(raw_stub) == 0 or len(raw_stub) > CHAINLOADER_RAW_PAD:
        raise ValueError(f"Chainloader raw stub length {len(raw_stub)} exceeds 0x{CHAINLOADER_RAW_PAD:x}")

    padded_stub = raw_stub + b"\x00" * (CHAINLOADER_RAW_PAD - len(raw_stub))
    comp = lzma_alone_compress(padded_stub, uboot_style=True, lzma_bin=lzma_bin)

    # Clean-room 0x200-byte TPHEAD containing only fields read by stock U-Boot
    tphead = bytearray(TPHEAD_LEN)
    struct.pack_into(">I", tphead, 0x04, TPHEAD_MAGIC)
    struct.pack_into(">I", tphead, 0x18, CHAINLOADER_LOAD)
    struct.pack_into(">I", tphead, 0x1C, CHAINLOADER_LOAD)
    struct.pack_into(">I", tphead, 0x5C, len(comp))
    struct.pack_into(">I", tphead, 0x60, FLASH_FIRMWARE_OFF)
    struct.pack_into(">I", tphead, 0x64, fw_size)

    used = TPHEAD_LEN + len(comp)
    if used > CHAINLOADER_PART_LEN:
        raise ValueError(f"TPHEAD+LZMA chainloader ({used} B) exceeds 0x{CHAINLOADER_PART_LEN:x}")

    return bytes(tphead) + comp + (b"\xFF" * (CHAINLOADER_PART_LEN - used))


def patch_dtb_initrd(dtb_bytes: bytes, initrd_start: int, initrd_end: int) -> bytes:
    """Set physical /chosen linux,initrd-start and linux,initrd-end via fdtput."""
    if (initrd_start & 0xFFF) != 0 or initrd_end <= initrd_start:
        raise ValueError(f"Invalid initrd physical range: 0x{initrd_start:08x}..0x{initrd_end:08x}")
    with tempfile.TemporaryDirectory(prefix="wdr5620_dtb_") as tmp:
        p = Path(tmp) / "board.dtb"
        p.write_bytes(dtb_bytes)
        subprocess.run(
            ["fdtput", "-t", "x", str(p), "/chosen", "linux,initrd-start", f"0x{initrd_start:x}"],
            check=True,
        )
        subprocess.run(
            ["fdtput", "-t", "x", str(p), "/chosen", "linux,initrd-end", f"0x{initrd_end:x}"],
            check=True,
        )
        return p.read_bytes()


def cmd_chainloader(args: argparse.Namespace) -> None:
    raw = Path(args.stub).read_bytes()
    out = build_chainloader(raw, fw_size=args.fw_size, lzma_bin=args.lzma_bin)
    Path(args.out).write_bytes(out)
    comp_len = struct.unpack_from(">I", out, 0x5C)[0]
    print(f"Wrote chainloader {args.out}: {len(out)} B (LZMA payload {comp_len} B / 0x{CHAINLOADER_PART_LEN - TPHEAD_LEN:x} B)")


def cmd_cpio(args: argparse.Namespace) -> None:
    init_p = Path(args.init) if args.init else None
    data = build_cpio_newc(Path(args.rootfs), init_script=init_p)
    Path(args.out).write_bytes(data)
    print(f"Wrote cpio {args.out}: {len(data)} B ({len(data)/1024:.1f} KiB)")


def cmd_kernel_uimage(args: argparse.Namespace) -> None:
    vmlinux = Path(args.vmlinux).read_bytes()
    dtb = Path(args.dtb).read_bytes()
    if args.initrd_start is not None or args.initrd_end is not None:
        if args.initrd_start is None or args.initrd_end is None:
            raise ValueError("Must provide both --initrd-start and --initrd-end")
        dtb = patch_dtb_initrd(dtb, args.initrd_start, args.initrd_end)
    combined = vmlinux + dtb
    comp = lzma_alone_compress(combined, uboot_style=False, lzma_bin=args.lzma_bin)
    uimg = build_uimage(
        comp,
        load=KERNEL_LOAD,
        ep=KERNEL_LOAD,
        img_type=IH_TYPE_KERNEL,
        comp=IH_COMP_LZMA,
        name=args.name.encode("ascii"),
    )
    Path(args.out).write_bytes(uimg)
    print(f"Wrote kernel uImage {args.out}: {len(uimg)} B (raw {len(combined)} B -> LZMA {len(comp)} B)")


def cmd_ramdisk_uimage(args: argparse.Namespace) -> None:
    cpio_data = Path(args.cpio).read_bytes()
    comp = lzma_alone_compress(cpio_data, uboot_style=False, lzma_bin=args.lzma_bin)
    uimg = build_uimage(
        comp,
        load=args.load,
        ep=0,
        img_type=IH_TYPE_RAMDISK,
        comp=IH_COMP_LZMA,
        name=args.name.encode("ascii"),
    )
    Path(args.out).write_bytes(uimg)
    print(f"Wrote ramdisk uImage {args.out}: {len(uimg)} B (raw {len(cpio_data)} B -> LZMA {len(comp)} B, load=0x{args.load:08x})")


def cmd_ramboot(args: argparse.Namespace) -> None:
    stub = Path(args.stub).read_bytes()
    if (len(stub) % 16) != 0:
        raise ValueError(f"ramboot stub length {len(stub)} is not 16-byte aligned")
    kimg = Path(args.kernel).read_bytes()
    kinfo = parse_uimage(kimg, 0)
    k_padded = kimg + (b"\x00" * ((-len(kimg)) & 3))

    if args.initrd:
        rimg = Path(args.initrd).read_bytes()
        rinfo = parse_uimage(rimg, 0)
        if int(rinfo["type"]) != IH_TYPE_RAMDISK:
            raise ValueError(f"Initrd uImage type is {rinfo['type']}, expected IH_TYPE_RAMDISK ({IH_TYPE_RAMDISK})")
        r_padded = rimg + (b"\x00" * ((-len(rimg)) & 3))
        total_in = len(k_padded) + len(r_padded)
        staged = (RAMBOOT_RELOC_BASE - total_in) & ~15
        # Verify uncompressed initrd fits cleanly between 0x81000000 and staged compressed buffer
        r_raw_len = struct.unpack("<Q", bytes(rinfo["payload"])[5:13])[0]
        if int(rinfo["load"]) + r_raw_len > staged:
            raise ValueError(
                f"Uncompressed initrd end 0x{int(rinfo['load']) + r_raw_len:08x} exceeds staged uImage 0x{staged:08x}"
            )
        payload = k_padded + r_padded
    else:
        total_in = len(k_padded)
        staged = (RAMBOOT_RELOC_BASE - total_in) & ~15
        payload = k_padded + b"\x00\x00\x00\x00"

    if RAMBOOT_STUB_BASE + len(stub) + len(payload) > staged:
        raise ValueError("ramboot image too large: overlaps staged buffer below 0x83800000")

    out = stub + payload
    Path(args.out).write_bytes(out)
    print(
        f"Wrote ramboot {args.out}: {len(out)} B ({len(out)/1024/1024:.2f} MiB), "
        f"stub={len(stub)} B, kernel=0x{kinfo['load']:08x}, staged=0x{staged:08x}"
    )


def _build_fw_payload(kernel_path: str, rootfs_path: str, padjffs2_bin: Optional[str], max_fw_size: int, reserve_jffs2: int) -> bytes:
    kimg = Path(kernel_path).read_bytes()
    parse_uimage(kimg, 0)
    rootfs = Path(rootfs_path).read_bytes()

    fw = bytearray(kimg + rootfs)
    if padjffs2_bin:
        with tempfile.TemporaryDirectory(prefix="wdr5620_pj_") as tmp:
            fw_p = Path(tmp) / "fw.bin"
            fw_p.write_bytes(bytes(fw))
            subprocess.run([padjffs2_bin, str(fw_p), "64"], check=True)
            fw = bytearray(fw_p.read_bytes())

    limit = max_fw_size - reserve_jffs2
    if len(fw) > limit:
        raise ValueError(
            f"Firmware payload {len(fw)} B exceeds limit {limit} B "
            f"(max_fw={max_fw_size}, reserve_jffs2={reserve_jffs2})"
        )
    return bytes(fw)


def cmd_opt2(args: argparse.Namespace) -> None:
    chain = bytearray(Path(args.chainloader).read_bytes())
    if len(chain) != CHAINLOADER_PART_LEN:
        raise ValueError(f"Chainloader must be 0x{CHAINLOADER_PART_LEN:x} B, got {len(chain)}")
    fw = _build_fw_payload(args.kernel, args.rootfs, args.padjffs2_bin, args.max_fw_size, args.reserve_jffs2)

    # Update TPHEAD +0x60/+0x64 cleanly for traceability (Option 3 ignores +0x60/+0x64)
    struct.pack_into(">II", chain, 0x60, FLASH_FIRMWARE_OFF, len(fw))
    out = bytes(chain) + fw
    Path(args.out).write_bytes(out)
    free_jffs2 = args.max_fw_size - len(fw)
    print(
        f"Wrote opt2 {args.out}: {len(out)} B (chain=0x{len(chain):x}, fw={len(fw)} B, "
        f"free overlay={free_jffs2} B / {free_jffs2 // 1024} KiB)"
    )


def cmd_sysupgrade(args: argparse.Namespace) -> None:
    fw = _build_fw_payload(args.kernel, args.rootfs, args.padjffs2_bin, args.max_fw_size, args.reserve_jffs2)
    out_p = Path(args.out)
    out_p.write_bytes(fw)

    if args.fwtool_bin:
        meta = {
            "metadata_version": "1.1",
            "compat_version": "1.0",
            "supported_devices": ["tplink,tl-wdr5620-v4-16m"],
            "version": {
                "dist": "OpenWrt",
                "version": args.openwrt_version,
                "revision": args.openwrt_revision,
                "target": "ramips/mt7620",
                "board": "tplink_tl-wdr5620-v4-16m",
            },
        }
        subprocess.run(
            [args.fwtool_bin, "-I", "-", str(out_p)],
            input=(json.dumps(meta) + "\n").encode("utf-8"),
            check=True,
        )

    free_jffs2 = args.max_fw_size - len(fw)
    print(
        f"Wrote sysupgrade {args.out}: {out_p.stat().st_size} B (fw={len(fw)} B, "
        f"free overlay={free_jffs2} B / {free_jffs2 // 1024} KiB)"
    )


def inspect_tphead_and_fw(buf: bytes, tphead_off: int, fw_off: int, max_total: Optional[int] = None) -> None:
    tphead = buf[tphead_off : tphead_off + TPHEAD_LEN]
    magic, load, ep, lz_len, roff, rlen = struct.unpack(">IIIIII", tphead[0x04:0x08] + tphead[0x18:0x20] + tphead[0x5C:0x68])
    # Re-unpack cleanly by exact offsets:
    magic = struct.unpack_from(">I", tphead, 0x04)[0]
    load = struct.unpack_from(">I", tphead, 0x18)[0]
    ep = struct.unpack_from(">I", tphead, 0x1C)[0]
    lz_len = struct.unpack_from(">I", tphead, 0x5C)[0]
    if magic != TPHEAD_MAGIC:
        raise ValueError(f"Bad TPHEAD magic 0x{magic:08x} at 0x{tphead_off:x}")
    if load != CHAINLOADER_LOAD or ep != CHAINLOADER_LOAD:
        raise ValueError(f"Unexpected TPHEAD load/ep: 0x{load:08x}/0x{ep:08x}")
    if TPHEAD_LEN + lz_len > CHAINLOADER_PART_LEN:
        raise ValueError(f"TPHEAD lz_len {lz_len} overflows 0x8000 slot")

    lz_blob = buf[tphead_off + TPHEAD_LEN : tphead_off + TPHEAD_LEN + lz_len]
    usize = struct.unpack("<Q", lz_blob[5:13])[0]
    if usize != CHAINLOADER_RAW_PAD:
        raise ValueError(f"TPHEAD LZMA uncompressed size is 0x{usize:x}, expected 0x{CHAINLOADER_RAW_PAD:x}")
    raw_stub = lzma.decompress(lz_blob)
    if len(raw_stub) != CHAINLOADER_RAW_PAD:
        raise ValueError(f"Decompressed chainloader len {len(raw_stub)} != 0x{CHAINLOADER_RAW_PAD:x}")

    kinfo = parse_uimage(buf, fw_off)
    sqfs_off = fw_off + int(kinfo["total_len"])
    if buf[sqfs_off : sqfs_off + 4] != b"hsqs":
        raise ValueError(f"Expected SquashFS 'hsqs' magic at 0x{sqfs_off:x}, got {buf[sqfs_off:sqfs_off+4]!r}")
    if max_total is not None and len(buf) > max_total:
        raise ValueError(f"Image size {len(buf)} exceeds max 0x{max_total:x}")

    print(
        f"  TPHEAD @0x{tphead_off:06x}: magic=0x{magic:08x} load=0x{load:08x} ep=0x{ep:08x} "
        f"lz_len={lz_len} B raw={len(raw_stub)} B\n"
        f"  Kernel uImage @0x{fw_off:06x}: name='{kinfo['name']}' size={kinfo['size']} B "
        f"load=0x{kinfo['load']:08x} ep=0x{kinfo['ep']:08x} hcrc=OK dcrc=OK\n"
        f"  SquashFS 'hsqs' @0x{sqfs_off:06x}"
    )


def cmd_inspect(args: argparse.Namespace) -> None:
    data = Path(args.image).read_bytes()
    kind = args.kind
    print(f"Inspecting [{kind}] {args.image} ({len(data)} B):")

    if kind == "chainloader":
        if len(data) != CHAINLOADER_PART_LEN:
            raise ValueError(f"Chainloader must be {CHAINLOADER_PART_LEN} B")
        tphead = data[:TPHEAD_LEN]
        lz_len = struct.unpack_from(">I", tphead, 0x5C)[0]
        raw = lzma.decompress(data[TPHEAD_LEN : TPHEAD_LEN + lz_len])
        print(f"  TPHEAD OK, decompressed {len(raw)} B, lz_len={lz_len} B")
    elif kind == "ramboot":
        # Find first uImage header (at 16-byte boundary after stub)
        off = None
        for cand in range(0x400, min(len(data), 0x10000), 16):
            if struct.unpack_from(">I", data, cand)[0] == UIMAGE_MAGIC:
                off = cand
                break
        if off is None:
            raise ValueError("Could not locate kernel uImage in ramboot image")
        kinfo = parse_uimage(data, off)
        kraw = lzma.decompress(bytes(kinfo["payload"]))
        pos = off + align_up(int(kinfo["total_len"]), 4)
        msg = (
            f"  Stub len={off} B, Kernel uImage @0x{off:x} size={kinfo['size']} B "
            f"(raw {len(kraw)} B) load=0x{kinfo['load']:08x} ep=0x{kinfo['ep']:08x} CRCs=OK"
        )
        total_in = align_up(int(kinfo["total_len"]), 4)
        if pos + UIMAGE_HDR_LEN <= len(data) and struct.unpack_from(">I", data, pos)[0] == UIMAGE_MAGIC:
            rinfo = parse_uimage(data, pos)
            rraw = lzma.decompress(bytes(rinfo["payload"]))
            total_in += align_up(int(rinfo["total_len"]), 4)
            staged = (RAMBOOT_RELOC_BASE - total_in) & ~15
            if int(rinfo["load"]) + len(rraw) > staged:
                raise ValueError("Ramboot initrd overlaps staged buffer")
            msg += (
                f"\n  Initrd uImage @0x{pos:x} size={rinfo['size']} B (raw {len(rraw)} B) "
                f"load=0x{rinfo['load']:08x} staged=0x{staged:08x} CRCs=OK"
            )
        print(msg)
    elif kind == "opt2":
        inspect_tphead_and_fw(data, 0, CHAINLOADER_PART_LEN)
    elif kind == "sysupgrade":
        kinfo = parse_uimage(data, 0)
        sqfs_off = int(kinfo["total_len"])
        if data[sqfs_off : sqfs_off + 4] != b"hsqs":
            raise ValueError(f"Expected SquashFS 'hsqs' magic at 0x{sqfs_off:x}, got {data[sqfs_off:sqfs_off+4]!r}")
        if len(data) > 0xFD0000:
            raise ValueError(f"Sysupgrade image size {len(data)} exceeds 16 MiB firmware partition 0xFD0000")
        meta_info = ""
        if args.fwtool_bin:
            raw_meta = subprocess.check_output([args.fwtool_bin, "-i", "-", args.image])
            meta = json.loads(raw_meta.decode("utf-8"))
            devs = meta.get("supported_devices", [])
            if "tplink,tl-wdr5620-v4-16m" not in devs:
                raise ValueError(f"fwtool supported_devices missing tplink,tl-wdr5620-v4-16m: {devs}")
            ver = meta.get("version", {})
            meta_info = f"\n  fwtool metadata: version={ver.get('version')} rev={ver.get('revision')} supported={devs}"
        print(
            f"  Kernel uImage @0x000000: name='{kinfo['name']}' size={kinfo['size']} B "
            f"load=0x{kinfo['load']:08x} ep=0x{kinfo['ep']:08x} hcrc=OK dcrc=OK\n"
            f"  SquashFS 'hsqs' @0x{sqfs_off:06x}{meta_info}"
        )
    else:
        raise ValueError(f"Unknown kind: {kind}")


def main() -> int:
    ap = argparse.ArgumentParser(description="TP-Link TL-WDR5620 v4 image packer & verifier")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("chainloader")
    p.add_argument("--stub", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--fw-size", type=parse_int, default=0)
    p.add_argument("--lzma-bin", default=None)
    p.set_defaults(func=cmd_chainloader)

    p = sub.add_parser("cpio")
    p.add_argument("--rootfs", required=True)
    p.add_argument("--init", default=None)
    p.add_argument("--out", required=True)
    p.set_defaults(func=cmd_cpio)

    p = sub.add_parser("kernel-uimage")
    p.add_argument("--vmlinux", required=True)
    p.add_argument("--dtb", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--lzma-bin", default=None)
    p.add_argument("--initrd-start", type=parse_int, default=None)
    p.add_argument("--initrd-end", type=parse_int, default=None)
    p.add_argument("--name", default="MIPS OpenWrt Linux")
    p.set_defaults(func=cmd_kernel_uimage)

    p = sub.add_parser("ramdisk-uimage")
    p.add_argument("--cpio", required=True)
    p.add_argument("--load", type=parse_int, default=0x81000000)
    p.add_argument("--out", required=True)
    p.add_argument("--lzma-bin", default=None)
    p.add_argument("--name", default="OpenWrt initramfs")
    p.set_defaults(func=cmd_ramdisk_uimage)

    p = sub.add_parser("ramboot")
    p.add_argument("--stub", required=True)
    p.add_argument("--kernel", required=True)
    p.add_argument("--initrd", default=None)
    p.add_argument("--out", required=True)
    p.set_defaults(func=cmd_ramboot)

    p = sub.add_parser("opt2")
    p.add_argument("--chainloader", required=True)
    p.add_argument("--kernel", required=True)
    p.add_argument("--rootfs", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--padjffs2-bin", default=None)
    p.add_argument("--max-fw-size", type=parse_int, default=0xFD0000)
    p.add_argument("--reserve-jffs2", type=parse_int, default=0)
    p.set_defaults(func=cmd_opt2)

    p = sub.add_parser("sysupgrade")
    p.add_argument("--kernel", required=True)
    p.add_argument("--rootfs", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--padjffs2-bin", default=None)
    p.add_argument("--fwtool-bin", default=None)
    p.add_argument("--max-fw-size", type=parse_int, default=0xFD0000)
    p.add_argument("--reserve-jffs2", type=parse_int, default=0)
    p.add_argument("--openwrt-version", default="unknown")
    p.add_argument("--openwrt-revision", default="unknown")
    p.set_defaults(func=cmd_sysupgrade)

    p = sub.add_parser("inspect")
    p.add_argument("--kind", choices=["chainloader", "ramboot", "opt2", "sysupgrade"], required=True)
    p.add_argument("--image", required=True)
    p.add_argument("--fwtool-bin", default=None)
    p.set_defaults(func=cmd_inspect)

    args = ap.parse_args()
    args.func(args)
    return 0


if __name__ == "__main__":
    sys.exit(main())
