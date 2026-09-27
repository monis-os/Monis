#!/usr/bin/env python3
"""mkusbimg.py - Convert a hybrid ISO into a USB disk image with a MonisFS data partition."""

import argparse
import os
import struct
import sys
import tempfile


def mkusbimg(iso_path: str, out_path: str, data_mb: int = 64) -> None:
    if data_mb <= 0:
        sys.exit("Error: --data-mb must be greater than 0")

    if not os.path.isfile(iso_path):
        sys.exit(f"Error: Input file '{iso_path}' does not exist")

    try:
        with open(iso_path, "rb") as f:
            iso_data = bytearray(f.read())
    except Exception as e:
        sys.exit(f"Error reading input file '{iso_path}': {e}")

    # Check for MBR signature at bytes 510-511
    if len(iso_data) < 512 or iso_data[510:512] != b"\x55\xaa":
        sys.exit("Error: Input file has no 0x55AA MBR signature")

    # Pad with zeros to a multiple of 1048576 bytes (1 MiB)
    mib = 1048576
    iso_len = len(iso_data)
    pad_len = (mib - (iso_len % mib)) % mib
    if pad_len > 0:
        iso_data.extend(b"\x00" * pad_len)
    padded_size = len(iso_data)

    start_lba = padded_size // 512
    sectors = data_mb * 2048
    new_end = start_lba + sectors

    # Inspect 4 MBR partition entries at offset 446
    free_entry_idx = None
    for i in range(4):
        offset = 446 + i * 16
        entry_bytes = iso_data[offset : offset + 16]
        if entry_bytes == b"\x00" * 16:
            if free_entry_idx is None:
                free_entry_idx = i
        else:
            ent_lba, ent_count = struct.unpack_from("<II", entry_bytes, 8)
            ent_end = ent_lba + ent_count
            if (ent_count > 0 and max(ent_lba, start_lba) < min(ent_end, new_end)) or (
                ent_count == 0 and start_lba <= ent_lba < new_end
            ):
                sys.exit(
                    f"Error: Existing partition {i} [LBA {ent_lba}, {ent_end}) overlaps new partition [LBA {start_lba}, {new_end})"
                )

    if free_entry_idx is None:
        sys.exit("Error: No free MBR partition entry exists")

    # Fill the first free MBR entry:
    # status 0x00, CHS 0xFE 0xFF 0xFF for both CHS fields, type 0x7F, start_lba, sectors
    new_entry = struct.pack(
        "<B3sB3sII",
        0x00,
        b"\xfe\xff\xff",
        0x7F,
        b"\xfe\xff\xff",
        start_lba,
        sectors,
    )
    target_offset = 446 + free_entry_idx * 16
    iso_data[target_offset : target_offset + 16] = new_entry

    # MonisFS superblock layout (512 bytes):
    # offset  0: b'MONISFS1'
    # offset  8: u32 version=1
    # offset 12: u32 sector_size=512
    # offset 16: u64 total_sectors=sectors
    # offset 24: u64 slot_sectors=(sectors-1)//2
    # offset 32: 32-byte label b'MONIS-DATA' zero padded
    # rest of sector: zero
    slot_sectors = (sectors - 1) // 2
    label = b"MONIS-DATA".ljust(32, b"\x00")
    superblock = struct.pack(
        "<8sIIQQ32s",
        b"MONISFS1",
        1,
        512,
        sectors,
        slot_sectors,
        label,
    )
    superblock = superblock.ljust(512, b"\x00")

    # Write output atomically using a temporary file in the target directory
    out_dir = os.path.dirname(os.path.abspath(out_path))
    if out_dir:
        os.makedirs(out_dir, exist_ok=True)

    temp_path = None
    try:
        temp_fd, temp_path = tempfile.mkstemp(prefix=".tmp_mkusbimg_", dir=out_dir if out_dir else None)
        with os.fdopen(temp_fd, "wb") as f:
            f.write(iso_data)
            f.write(superblock)
            remaining_bytes = (sectors - 1) * 512
            chunk_size = 1048576
            zero_chunk = b"\x00" * chunk_size
            while remaining_bytes > 0:
                to_write = min(remaining_bytes, chunk_size)
                if to_write == chunk_size:
                    f.write(zero_chunk)
                else:
                    f.write(b"\x00" * to_write)
                remaining_bytes -= to_write
            f.flush()
            os.fsync(f.fileno())

        os.replace(temp_path, out_path)
        temp_path = None
    finally:
        if temp_path and os.path.exists(temp_path):
            try:
                os.remove(temp_path)
            except OSError:
                pass

    print(f"{out_path}: data partition at LBA {start_lba}, {data_mb} MiB")


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Convert a hybrid ISO into a USB disk image with a MonisFS data partition."
    )
    parser.add_argument("iso", metavar="IN.iso", help="Input hybrid ISO file")
    parser.add_argument("out", metavar="OUT.img", help="Output disk image file")
    parser.add_argument(
        "--data-mb",
        type=int,
        default=64,
        help="Size of data partition in MiB (default: 64)",
    )

    args = parser.parse_args()
    mkusbimg(args.iso, args.out, data_mb=args.data_mb)


if __name__ == "__main__":
    main()
