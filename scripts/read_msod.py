#!/usr/bin/env python3
"""Read /home/logs/msod.log (and dmesg.log / wifi.log) from a Monis USB image or PhysicalDrive."""
import io
import os
import struct
import sys
import tarfile
import zlib


def read_msod(path: str, show_dmesg: bool = False) -> int:
    with open(path, "rb") as f:
        mbr = f.read(512)
        part_lba = None
        part_sectors = None
        for i in range(4):
            ent = mbr[446 + i * 16 : 462 + i * 16]
            ptype = ent[4]
            if ptype == 0x7F:
                part_lba, part_sectors = struct.unpack_from("<II", ent, 8)
                break
        if part_lba is None:
            print(f"No Monis data partition (type 0x7F) found in {path}")
            return 1

        if part_sectors and part_sectors >= 16:
            f.seek((part_lba + part_sectors - 8) * 512)
            raw = f.read(4096)
            rmagic, rlen, rcrc = struct.unpack_from("<8sII", raw, 0)
            if rmagic == b"MSODLOG1" and 0 < rlen <= 4080:
                payload = raw[16 : 16 + rlen]
                if (zlib.crc32(payload) & 0xFFFFFFFF) == rcrc:
                    print("=== Raw Panic MSODLOG1 ===")
                    print(payload.decode("utf-8", errors="replace"))

        f.seek(part_lba * 512)
        sb = f.read(512)
        magic, ver, sec_sz, total_sec, slot_sec = struct.unpack_from("<8sIIQQ", sb, 0)
        if not slot_sec:
            print(f"Invalid MonisFS superblock at LBA {part_lba}: magic={magic!r}")
            return 1

        best = None
        for slot in (0, 1):
            hdr_lba = part_lba + 1 + slot * slot_sec
            f.seek(hdr_lba * 512)
            hdr = f.read(512)
            smagic, gen, data_len, crc, files, saved_at = struct.unpack_from("<8sQQIIQ", hdr, 0)
            if smagic == b"MSNAPSHT" and data_len > 0:
                if best is None or gen > best[0]:
                    best = (gen, hdr_lba + 1, data_len, files, saved_at)

        if best is None:
            print("No saved MSNAPSHT snapshot found yet (Monis hasn't flushed /home to USB yet).")
            return 2

        gen, data_lba, data_len, files, saved_at = best
        f.seek(data_lba * 512)
        tar_bytes = f.read(data_len)

    print(f"=== MonisFS Snapshot gen={gen}, files={files}, bytes={data_len} ===")
    with tarfile.open(fileobj=io.BytesIO(tar_bytes), mode="r:*") as tf:
        found_msod = False
        for m in tf.getmembers():
            if m.name.endswith("logs/msod.log"):
                found_msod = True
                print("\n--- home/logs/msod.log ---")
                print(tf.extractfile(m).read().decode("utf-8", errors="replace"))
            elif show_dmesg and m.name.endswith(("logs/dmesg.log", "logs/wifi.log")):
                print(f"\n--- {m.name} ---")
                print(tf.extractfile(m).read().decode("utf-8", errors="replace"))
        if not found_msod:
            print("No home/logs/msod.log in latest snapshot (no panic logged).")
    return 0


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print("Usage: read_msod.py <monis-usb.img | \\\\.\\PhysicalDriveN> [--dmesg]")
        sys.exit(1)
    sys.exit(read_msod(sys.argv[1], "--dmesg" in sys.argv[2:]))
