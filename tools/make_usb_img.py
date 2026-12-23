#!/usr/bin/env python3
"""
Create a bootable BIOS+UEFI FAT32 USB disk image (MBR partition 1, type 0x0C,
LBA 2048 aligned) populated from an input root directory, supporting VFAT LFNs.
"""

import math
import os
import struct
import sys

SECTOR_SIZE = 512
PART_LBA = 2048
SECTORS_PER_CLUSTER = 8  # 4 KiB clusters -> standard FAT32 (>= 65525 clusters at ~260 MiB? Or let's check!)
# Note: FAT32 requires >= 65525 clusters if SPC=8 (~260 MiB), OR with SPC=1 (~33 MiB)!
# Using SPC=1 (512-byte clusters) gives > 65525 clusters at just 34 MiB! Let's use 40 MiB image with SPC=1!


def lfn_checksum(short11: bytes) -> int:
    s = 0
    for b in short11:
        s = (((s & 1) << 7) + (s >> 1) + b) & 0xFF
    return s


def make_short_name(name: str, used: set) -> bytes:
    upper = name.upper()
    if "." in upper:
        base, ext = upper.rsplit(".", 1)
    else:
        base, ext = upper, ""
    base = "".join(c if (c.isalnum() or c in "_-$~") else "_" for c in base)
    ext = "".join(c if (c.isalnum() or c in "_-$~") else "_" for c in ext)[:3]

    # Exact fit?
    if len(base) <= 8 and len(ext) <= 3 and upper == f"{base}.{ext}" if ext else upper == base:
        cand = base.ljust(8).encode("ascii") + ext.ljust(3).encode("ascii")
        if cand not in used:
            used.add(cand)
            return cand

    for idx in range(1, 999):
        sfx = f"~{idx}"
        b = (base[: 8 - len(sfx)] + sfx).ljust(8)
        e = ext.ljust(3)
        cand = (b + e).encode("ascii")
        if cand not in used:
            used.add(cand)
            return cand
    raise RuntimeError(f"Too many short-name collisions for {name}")


def encode_lfn_entries(name: str, short11: bytes) -> bytes:
    chk = lfn_checksum(short11)
    # UCS-2 null-terminated, padded with 0xFFFF to multiple of 13 chars
    chars = [ord(c) for c in name]
    chars.append(0x0000)
    while len(chars) % 13 != 0:
        chars.append(0xFFFF)

    num_entries = len(chars) // 13
    out = bytearray()
    for seq in range(num_entries, 0, -1):
        chunk = chars[(seq - 1) * 13 : seq * 13]
        ord_byte = seq | (0x40 if seq == num_entries else 0)
        e = bytearray(32)
        e[0] = ord_byte
        struct.pack_into("<5H", e, 1, *chunk[0:5])
        e[11] = 0x0F  # LFN attr
        e[12] = 0x00
        e[13] = chk
        struct.pack_into("<6H", e, 14, *chunk[5:11])
        struct.pack_into("<H", e, 26, 0)
        struct.pack_into("<2H", e, 28, *chunk[11:13])
        out.extend(e)
    return bytes(out)


def main():
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} <src_dir> <out_img>")
        sys.exit(1)

    src_dir = os.path.abspath(sys.argv[1])
    out_img = os.path.abspath(sys.argv[2])

    # 64 MiB image with 1 sector/cluster -> ~128k clusters (valid FAT32); the free part
    # holds the saved state of the system and downloads
    total_mib = 64
    total_sectors = (total_mib * 1024 * 1024) // SECTOR_SIZE
    part_sectors = total_sectors - PART_LBA
    spc = 1
    reserved_sectors = 32
    num_fats = 2
    # Compute FAT size for FAT32
    tmp_clusters = (part_sectors - reserved_sectors) // spc
    fat_sectors = (tmp_clusters * 4 + SECTOR_SIZE - 1) // SECTOR_SIZE
    data_start_lba = PART_LBA + reserved_sectors + num_fats * fat_sectors
    total_clusters = (total_sectors - data_start_lba) // spc
    assert total_clusters >= 65525, f"Too few clusters for FAT32: {total_clusters}"

    img = bytearray(total_sectors * SECTOR_SIZE)

    def write_sector(lba: int, data: bytes):
        off = lba * SECTOR_SIZE
        img[off : off + len(data)] = data

    # 1. Protective / Bootable MBR Partition 1 (0x0C FAT32 LBA, bootable 0x80)
    mbr = bytearray(512)
    struct.pack_into("<BBBBBBBBII", mbr, 446,
                     0x80, 0xFE, 0xFF, 0xFF, 0x0C, 0xFE, 0xFF, 0xFF,
                     PART_LBA, part_sectors)
    mbr[440:444] = os.urandom(4)  # disk id: tells the boot stick from other sticks
    mbr[510] = 0x55
    mbr[511] = 0xAA
    write_sector(0, mbr)

    # 2. FAT32 VBR (sector PART_LBA) + FSInfo (PART_LBA + 1)
    vbr = bytearray(512)
    vbr[0:3] = b"\xEB\x58\x90"
    vbr[3:11] = b"AIOSFAT "
    struct.pack_into("<HBHBHHBHHHIII", vbr, 11,
                     SECTOR_SIZE, spc, reserved_sectors, num_fats, 0,
                     0, 0xF8, 0, 63, 255, PART_LBA, part_sectors, fat_sectors)
    struct.pack_into("<HHIHH12sBBBI11s8s", vbr, 40,
                     0, 0, 2, 1, 6, b"\x00" * 12,
                     0x80, 0, 0x29, 0x41494F53, b"AI-OS USB  ", b"FAT32   ")
    vbr[510] = 0x55
    vbr[511] = 0xAA
    write_sector(PART_LBA, vbr)
    write_sector(PART_LBA + 6, vbr)

    fsi = bytearray(512)
    struct.pack_into("<I", fsi, 0, 0x41615252)
    struct.pack_into("<I", fsi, 484, 0x61417272)
    struct.pack_into("<II", fsi, 488, 0xFFFFFFFF, 3)
    fsi[510] = 0x55
    fsi[511] = 0xAA
    write_sector(PART_LBA + 1, fsi)
    write_sector(PART_LBA + 7, fsi)

    # 3. Cluster & FAT allocator
    fat = [0] * (fat_sectors * SECTOR_SIZE // 4)
    fat[0] = 0x0FFFFFF8
    fat[1] = 0x0FFFFFFF
    fat[2] = 0x0FFFFFFF  # Root directory cluster 2
    next_cluster = 3

    def alloc_chain(n_clusters: int) -> list:
        nonlocal next_cluster
        if n_clusters <= 0:
            n_clusters = 1
        chain = []
        for _ in range(n_clusters):
            c = next_cluster
            next_cluster += 1
            if c >= total_clusters + 2:
                raise RuntimeError("USB image out of space")
            chain.append(c)
        for i, c in enumerate(chain):
            fat[c] = chain[i + 1] if i + 1 < len(chain) else 0x0FFFFFFF
        return chain

    def write_cluster_data(chain: list, data: bytes):
        csize = spc * SECTOR_SIZE
        for idx, c in enumerate(chain):
            lba = data_start_lba + (c - 2) * spc
            chunk = data[idx * csize : (idx + 1) * csize]
            if len(chunk) < csize:
                chunk = chunk + b"\x00" * (csize - len(chunk))
            write_sector(lba, chunk)

    def make_dot_entries(self_c: int, parent_c: int) -> bytearray:
        buf = bytearray()
        for nm, cl in [(b".          ", self_c), (b"..         ", parent_c)]:
            e = bytearray(32)
            e[0:11] = nm
            e[11] = 0x10
            struct.pack_into("<HH", e, 20, (cl >> 16) & 0xFFFF, 0)
            struct.pack_into("<HHI", e, 26, cl & 0xFFFF, 0, 0)  # careful: 26=lo, 28=size
            struct.pack_into("<HI", e, 26, cl & 0xFFFF, 0)
            buf.extend(e)
        return buf

    def build_dir(host_path: str, my_cluster: int, parent_cluster: int, is_root: bool):
        entries = bytearray()
        if is_root:
            vol = bytearray(32)
            vol[0:11] = b"AI-OS USB  "
            vol[11] = 0x08
            entries.extend(vol)
        else:
            for nm, cl in [(b".          ", my_cluster), (b"..         ", parent_cluster)]:
                e = bytearray(32)
                e[0:11] = nm
                e[11] = 0x10
                struct.pack_into("<H", e, 20, (cl >> 16) & 0xFFFF)
                struct.pack_into("<HI", e, 26, cl & 0xFFFF, 0)
                entries.extend(e)

        used_short = set()
        items = sorted(os.listdir(host_path))
        for item in items:
            full = os.path.join(host_path, item)
            short11 = make_short_name(item, used_short)
            entries.extend(encode_lfn_entries(item, short11))

            e = bytearray(32)
            e[0:11] = short11
            if os.path.isdir(full):
                sub_chain = alloc_chain(1)
                sub_c = sub_chain[0]
                e[11] = 0x10
                struct.pack_into("<H", e, 20, (sub_c >> 16) & 0xFFFF)
                struct.pack_into("<HI", e, 26, sub_c & 0xFFFF, 0)
                entries.extend(e)

                # Build child directory contents into temp buffer and chain properly
                child_bytes = collect_dir(full, sub_c, my_cluster)
                csize = spc * SECTOR_SIZE
                needed = max(1, (len(child_bytes) + csize - 1) // csize)
                if needed == 1:
                    fat[sub_c] = 0x0FFFFFFF
                    write_cluster_data([sub_c], child_bytes)
                else:
                    rest = alloc_chain(needed - 1)
                    full_chain = [sub_c] + rest
                    for idx, c in enumerate(full_chain):
                        fat[c] = full_chain[idx + 1] if idx + 1 < len(full_chain) else 0x0FFFFFFF
                    write_cluster_data(full_chain, child_bytes)
            else:
                with open(full, "rb") as f:
                    data = f.read()
                fsize = len(data)
                if fsize == 0:
                    f_c = 0
                else:
                    csize = spc * SECTOR_SIZE
                    chain = alloc_chain((fsize + csize - 1) // csize)
                    f_c = chain[0]
                    write_cluster_data(chain, data)
                e[11] = 0x20
                struct.pack_into("<H", e, 20, (f_c >> 16) & 0xFFFF)
                struct.pack_into("<HI", e, 26, f_c & 0xFFFF, fsize)
                entries.extend(e)
        return bytes(entries)

    def collect_dir(host_path: str, my_cluster: int, parent_cluster: int) -> bytes:
        return build_dir(host_path, my_cluster, parent_cluster, is_root=False)

    # Note: sub_chain(4) wasted 3 clusters before we noticed — clean alloc_chain(1) for dirs instead:
    # Let's keep it clean: re-use alloc_chain(1) inside build_dir cleanly by writing root below.
    root_bytes = build_dir(src_dir, 2, 2, is_root=True)
    csize = spc * SECTOR_SIZE
    needed = max(1, (len(root_bytes) + csize - 1) // csize)
    if needed == 1:
        fat[2] = 0x0FFFFFFF
        write_cluster_data([2], root_bytes)
    else:
        rest = alloc_chain(needed - 1)
        root_chain = [2] + rest
        for idx, c in enumerate(root_chain):
            fat[c] = root_chain[idx + 1] if idx + 1 < len(root_chain) else 0x0FFFFFFF
        write_cluster_data(root_chain, root_bytes)

    # 4. Write both FAT copies
    fat_bytes = struct.pack(f"<{len(fat)}I", *fat)
    fat1_lba = PART_LBA + reserved_sectors
    fat2_lba = fat1_lba + fat_sectors
    for s in range(fat_sectors):
        chunk = fat_bytes[s * SECTOR_SIZE : (s + 1) * SECTOR_SIZE]
        write_sector(fat1_lba + s, chunk)
        write_sector(fat2_lba + s, chunk)

    with open(out_img, "wb") as f:
        f.write(img)

    print(f"[USB-IMG] Created {out_img} ({len(img)} bytes, FAT32 clusters used={next_cluster})")


if __name__ == "__main__":
    main()
