#!/usr/bin/env python3
"""mkusbimg.py - Convert a hybrid ISO into a USB disk image with a MonisFS
data partition, and (WP-199) an optional EFI System Partition so the same
stick boots both BIOS (via the ISO's own El Torito boot) and UEFI."""

import argparse
import os
import struct
import subprocess
import sys
import tempfile


def _build_esp_bytes(efi_file: str, sectors: int) -> bytes:
    """Builds `sectors` 512-byte sectors of FAT32 ESP content (via mtools)
    holding EFI/BOOT/BOOTX64.EFI, and returns them as raw bytes."""
    with tempfile.TemporaryDirectory() as td:
        img = os.path.join(td, "esp.img")
        with open(img, "wb") as f:
            f.truncate(sectors * 512)
        subprocess.run(["mformat", "-i", img, "-F", "::"], check=True)
        subprocess.run(["mmd", "-i", img, "::EFI"], check=True)
        subprocess.run(["mmd", "-i", img, "::EFI/BOOT"], check=True)
        subprocess.run(["mcopy", "-i", img, efi_file, "::EFI/BOOT/BOOTX64.EFI"], check=True)
        with open(img, "rb") as f:
            return f.read()


def mkusbimg(iso_path: str, out_path: str, data_mb: int = 64, efi_file: str = None, esp_mb: int = 48, payload_file: str = None) -> None:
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

    # If an ESP is requested, it is laid out right after the MonisFS data
    # partition (its own aligned region, entirely separate from the data
    # partition's LBA range).
    esp_start_lba = None
    esp_sectors = None
    if efi_file is not None:
        esp_mb = max(esp_mb, os.path.getsize(efi_file) // (1024 * 1024) + 24)   # WP-210: initrd now >48 MiB
        esp_sectors = esp_mb * 2048
        esp_start_lba = new_end

    # WP-216: the read-only payload image (Firefox, CJK font...) gets its own partition, type 0x7E,
    # right after the ESP. The kernel reads it on demand through its EHCI driver and only accepts a
    # partition of this type that starts with the MONPAYLD header; nothing ever writes to it.
    pl_start_lba = pl_sectors = None
    if payload_file is not None:
        pl_mb = (os.path.getsize(payload_file) + mib - 1) // mib
        pl_sectors = pl_mb * 2048
        pl_start_lba = (esp_start_lba + esp_sectors) if esp_start_lba is not None else new_end

    def check_overlap(cand_lba, cand_end, label):
        for i in range(4):
            offset = 446 + i * 16
            entry_bytes = iso_data[offset : offset + 16]
            if entry_bytes == b"\x00" * 16:
                continue
            ent_lba, ent_count = struct.unpack_from("<II", entry_bytes, 8)
            ent_end = ent_lba + ent_count
            if (ent_count > 0 and max(ent_lba, cand_lba) < min(ent_end, cand_end)) or (
                ent_count == 0 and cand_lba <= ent_lba < cand_end
            ):
                sys.exit(
                    f"Error: Existing partition {i} [LBA {ent_lba}, {ent_end}) overlaps {label} [LBA {cand_lba}, {cand_end})"
                )

    check_overlap(start_lba, new_end, "new MonisFS data partition")
    if esp_start_lba is not None:
        check_overlap(esp_start_lba, esp_start_lba + esp_sectors, "new ESP")
    if pl_start_lba is not None:
        check_overlap(pl_start_lba, pl_start_lba + pl_sectors, "new payload partition")

    # Find free MBR partition entries at offset 446 (4 entries of 16 bytes).
    free_entries = [i for i in range(4) if iso_data[446 + i * 16 : 446 + i * 16 + 16] == b"\x00" * 16]
    needed = (2 if efi_file is not None else 1) + (1 if payload_file is not None else 0)
    if len(free_entries) < needed:
        sys.exit(f"Error: need {needed} free MBR partition entries, only {len(free_entries)} available")

    # Fill a free MBR entry for the MonisFS data partition:
    # status 0x00, CHS 0xFE 0xFF 0xFF for both CHS fields, type 0x7F, start_lba, sectors
    data_entry_idx = free_entries[0]
    new_entry = struct.pack(
        "<B3sB3sII",
        0x00,
        b"\xfe\xff\xff",
        0x7F,
        b"\xfe\xff\xff",
        start_lba,
        sectors,
    )
    target_offset = 446 + data_entry_idx * 16
    iso_data[target_offset : target_offset + 16] = new_entry

    if efi_file is not None:
        # ESP entry: type 0xEF (EFI System Partition), not marked bootable
        # (the ISO's own El Torito entry stays the boot flag for BIOS; OVMF
        # scans the GPT/MBR partition table for an ESP by type regardless of
        # the boot flag).
        esp_entry_idx = free_entries[1]
        esp_entry = struct.pack(
            "<B3sB3sII",
            0x00,
            b"\xfe\xff\xff",
            0xEF,
            b"\xfe\xff\xff",
            esp_start_lba,
            esp_sectors,
        )
        iso_data[446 + esp_entry_idx * 16 : 446 + esp_entry_idx * 16 + 16] = esp_entry

    if payload_file is not None:
        pl_idx = free_entries[2 if efi_file is not None else 1]
        pl_entry = struct.pack("<B3sB3sII", 0x00, b"\xfe\xff\xff", 0x7E, b"\xfe\xff\xff", pl_start_lba, pl_sectors)
        iso_data[446 + pl_idx * 16 : 446 + pl_idx * 16 + 16] = pl_entry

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

    if efi_file is not None:
        # WP-202: EDK2's partition driver tries GPT, then El Torito, then MBR and stops at
        # the first hit. The grub-mkrescue ISO carries an El Torito boot record, so OVMF
        # exposed the stick as a CD-ROM and never looked at the MBR (ESP never mounted:
        # "failed to load Boot0001 ... Not Found", dropping to the EFI shell). Blank the
        # boot-record identifier so only the MBR (data partition + type-0xEF ESP) is
        # seen. BIOS boot uses GRUB's MBR code + the ISO9660 PVD, not El Torito.
        iso_data = bytearray(iso_data)
        for sec in range(16, 32):
            off = sec * 2048
            if off + 2048 > len(iso_data) or iso_data[off + 1 : off + 6] != b"CD001":
                break
            if iso_data[off] == 0 and iso_data[off + 7 : off + 30] == b"EL TORITO SPECIFICATION":
                iso_data[off + 7 : off + 39] = bytes(32)
            if iso_data[off] == 255:
                break
        iso_data = bytes(iso_data)

    esp_bytes = None
    if efi_file is not None:
        esp_bytes = _build_esp_bytes(efi_file, esp_sectors)
        assert len(esp_bytes) == esp_sectors * 512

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
            if esp_bytes is not None:
                f.write(esp_bytes)
            if payload_file is not None:
                written = 0
                with open(payload_file, "rb") as pf:
                    while True:
                        chunk = pf.read(chunk_size)
                        if not chunk:
                            break
                        f.write(chunk)
                        written += len(chunk)
                f.write(b"\x00" * (pl_sectors * 512 - written))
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

    if payload_file is not None:
        print(f"{out_path}: payload partition (type 0x7E) at LBA {pl_start_lba}, {pl_sectors // 2048} MiB")
    msg = f"{out_path}: data partition at LBA {start_lba}, {data_mb} MiB"
    if efi_file is not None:
        msg += f"; ESP at LBA {esp_start_lba}, {esp_mb} MiB"
    print(msg)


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
    parser.add_argument(
        "--efi",
        metavar="BOOTX64.EFI",
        default=None,
        help="Also add a FAT32 EFI System Partition (type 0xEF) holding EFI/BOOT/BOOTX64.EFI at this path (WP-199)",
    )
    parser.add_argument(
        "--esp-mb",
        type=int,
        default=48,
        help="Size of the ESP in MiB when --efi is given (default: 48)",
    )

    parser.add_argument("--payload", metavar="payload.img", default=None,
                        help="Add the read-only payload image as a type 0x7E partition (WP-216)")
    args = parser.parse_args()
    mkusbimg(args.iso, args.out, data_mb=args.data_mb, efi_file=args.efi, esp_mb=args.esp_mb,
             payload_file=args.payload)


if __name__ == "__main__":
    main()
