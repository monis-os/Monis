#!/usr/bin/env python3
"""mkespimg.py EFI_FILE OUT.img [SIZE_MB]

Builds a small raw disk image with an MBR partition table and one FAT32
EFI System Partition (type 0xEF) containing EFI/BOOT/BOOTX64.EFI, using
mtools (mformat/mcopy) so no root/loopback mounting is required.

Used for WP-199 (UEFI boot without hybrid ISOs): build/monis-efi.img is
the whole boot medium for `make run-uefi`/`make test-uefi` -- a single
self-contained standalone GRUB EFI file (see scripts/mkstandalone_efi.sh)
is the only thing the ESP needs to hold, since the kernel and initrd are
embedded inside that EFI file's own memdisk.
"""
import argparse
import os
import struct
import subprocess
import sys
import tempfile


def run(cmd):
    subprocess.run(cmd, check=True)


def mkespimg(efi_file: str, out_path: str, size_mb: int = 48, payload_file: str = None, data_mb: int = 0) -> None:
    if not os.path.isfile(efi_file):
        sys.exit(f"Error: EFI file '{efi_file}' does not exist")
    if payload_file is not None and not os.path.isfile(payload_file):
        sys.exit(f"Error: payload file '{payload_file}' does not exist")

    mib = 1024 * 1024
    pl_mb = (os.path.getsize(payload_file) + mib - 1) // mib if payload_file is not None else 0
    data_mb = max(0, int(data_mb))
    # WP-210: the EFI binary embeds the whole initrd (Linux sysroot included); grow the ESP to fit.
    esp_mb = max(size_mb, os.path.getsize(efi_file) // mib + 24)
    total_mb = 1 + esp_mb + data_mb + pl_mb

    sector = 512
    total_sectors = total_mb * mib // sector
    # Leave 1 MiB (2048 sectors) at the start for the MBR/alignment, like a
    # normal partitioned disk (no ISO9660 CD001 signature at 0x8000, so Rufus
    # always flashes this image in raw DD disk-image mode).
    part_start = 2048
    esp_sectors = esp_mb * 2048
    data_start = part_start + esp_sectors
    data_sectors = data_mb * 2048
    pl_start = data_start + data_sectors
    pl_sectors = pl_mb * 2048

    out_dir = os.path.dirname(os.path.abspath(out_path)) or "."
    os.makedirs(out_dir, exist_ok=True)

    with tempfile.TemporaryDirectory() as td:
        img = os.path.join(td, "disk.img")
        with open(img, "wb") as f:
            # Truncate to the end of the ESP first so mformat sizes FAT32 to esp_sectors exactly.
            f.truncate((part_start + esp_sectors) * sector)

        # MBR: protective/simple partition table:
        #   entry 0 = type 0xEF (EFI System Partition, bootable 0x80)
        #   optional entry = type 0x7F (MonisFS /home persistence data partition)
        #   optional entry = type 0x7E (read-only MONPAYLD payload partition: Firefox, CJK font, firmware)
        entries = [
            struct.pack(
                "<B3sB3sII",
                0x80,  # bootable, so firmware/BIOSes/Rufus that check the flag are happy
                b"\xfe\xff\xff",
                0xEF,
                b"\xfe\xff\xff",
                part_start,
                esp_sectors,
            )
        ]
        if data_sectors > 0:
            entries.append(
                struct.pack(
                    "<B3sB3sII",
                    0x00,
                    b"\xfe\xff\xff",
                    0x7F,
                    b"\xfe\xff\xff",
                    data_start,
                    data_sectors,
                )
            )
        if payload_file is not None:
            entries.append(
                struct.pack(
                    "<B3sB3sII",
                    0x00,
                    b"\xfe\xff\xff",
                    0x7E,
                    b"\xfe\xff\xff",
                    pl_start,
                    pl_sectors,
                )
            )
        while len(entries) < 4:
            entries.append(b"\x00" * 16)

        with open(img, "r+b") as f:
            f.seek(446)
            for ent in entries:
                f.write(ent)
            f.seek(510)
            f.write(b"\x55\xaa")

        # Format just the partition region as FAT32 via mtools, addressing it
        # directly with mtools' "image@@byte-offset" syntax (no loopback
        # mount, no mtoolsrc drive letters needed).
        part_spec = f"{img}@@{part_start * sector}"
        run(["mformat", "-i", part_spec, "-F", "::"])
        run(["mmd", "-i", part_spec, "::EFI"])
        run(["mmd", "-i", part_spec, "::EFI/BOOT"])
        run(["mcopy", "-i", part_spec, efi_file, "::EFI/BOOT/BOOTX64.EFI"])

        if data_sectors > 0 or payload_file is not None:
            # Fast-path: if out_path already exists with the exact same layout and
            # payload bytes (mtime & header match), only overwrite the prefix up to
            # the payload partition instead of copying 1.3+ GiB twice across /mnt/d.
            can_reuse_payload = False
            if payload_file is not None and os.path.isfile(out_path) and os.path.getsize(out_path) == total_sectors * sector:
                if os.path.getmtime(out_path) >= os.path.getmtime(payload_file):
                    with open(out_path, "rb") as ef, open(payload_file, "rb") as pf:
                        ef.seek(446)
                        old_mbr = ef.read(64)
                        ef.seek(pl_start * sector)
                        old_hdr = ef.read(4096)
                        new_hdr = pf.read(4096)
                    if old_mbr == b"".join(entries) and old_hdr == new_hdr:
                        can_reuse_payload = True

            if can_reuse_payload:
                with open(out_path, "r+b") as dst, open(img, "rb") as src:
                    dst.seek(0)
                    while True:
                        chunk = src.read(4 * mib)
                        if not chunk:
                            break
                        dst.write(chunk)
                    if data_sectors > 0:
                        slot_sectors = (data_sectors - 1) // 2
                        label = b"MONIS-DATA".ljust(32, b"\x00")
                        superblock = struct.pack(
                            "<8sIIQQ32s", b"MONISFS1", 1, 512, data_sectors, slot_sectors, label,
                        ).ljust(512, b"\x00")
                        dst.seek(data_start * sector)
                        dst.write(superblock)
                        # Zero first 1 MiB of MonisFS data partition so fresh test runs start clean
                        dst.write(b"\x00" * (mib - 512))
                msg = f"{out_path}: {total_mb} MiB (fast-updated ESP), ESP at LBA {part_start} ({esp_sectors} sectors)"
                if data_sectors > 0:
                    msg += f", data (0x7F) at LBA {data_start} ({data_sectors} sectors)"
                msg += f", payload (0x7E) at LBA {pl_start} ({pl_sectors} sectors)"
                print(msg)
                return

            with open(img, "r+b") as f:
                f.truncate(total_sectors * sector)
                if data_sectors > 0:
                    slot_sectors = (data_sectors - 1) // 2
                    label = b"MONIS-DATA".ljust(32, b"\x00")
                    superblock = struct.pack(
                        "<8sIIQQ32s",
                        b"MONISFS1",
                        1,
                        512,
                        data_sectors,
                        slot_sectors,
                        label,
                    ).ljust(512, b"\x00")
                    f.seek(data_start * sector)
                    f.write(superblock)
                if payload_file is not None:
                    f.seek(pl_start * sector)
                    with open(payload_file, "rb") as pf:
                        while True:
                            chunk = pf.read(4 * mib)
                            if not chunk:
                                break
                            f.write(chunk)

        tmp_out = out_path + ".tmp"
        # img lives under a TemporaryDirectory (usually /tmp), which can be a
        # different filesystem/device than out_path -- os.rename/os.replace
        # cannot cross devices, so copy the bytes across instead.
        with open(img, "rb") as src, open(tmp_out, "wb") as dst:
            while True:
                chunk = src.read(4 * mib)
                if not chunk:
                    break
                dst.write(chunk)
        os.replace(tmp_out, out_path)

    msg = f"{out_path}: {total_mb} MiB, ESP at LBA {part_start} ({esp_sectors} sectors)"
    if data_sectors > 0:
        msg += f", data (0x7F) at LBA {data_start} ({data_sectors} sectors)"
    if payload_file is not None:
        msg += f", payload (0x7E) at LBA {pl_start} ({pl_sectors} sectors)"
    print(msg)


def main() -> None:
    p = argparse.ArgumentParser(description="Build a UEFI ESP disk image (optionally with 0x7F data and 0x7E payload partitions)")
    p.add_argument("efi_file", help="Path to BOOTX64.EFI")
    p.add_argument("out_path", help="Output disk image path")
    p.add_argument("size_mb", nargs="?", type=int, default=48, help="Minimum ESP size in MiB (default: 48)")
    p.add_argument("--payload", default=None, help="Optional payload image path for type 0x7E partition")
    p.add_argument("--data-mb", type=int, default=0, help="Optional MonisFS data partition size in MiB (type 0x7F)")
    args = p.parse_args()
    mkespimg(args.efi_file, args.out_path, args.size_mb, args.payload, args.data_mb)


if __name__ == "__main__":
    main()
