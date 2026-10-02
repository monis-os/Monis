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
import os
import struct
import subprocess
import sys
import tempfile


def run(cmd):
    subprocess.run(cmd, check=True)


def mkespimg(efi_file: str, out_path: str, size_mb: int = 48) -> None:
    if not os.path.isfile(efi_file):
        sys.exit(f"Error: EFI file '{efi_file}' does not exist")
    # WP-210: the EFI binary embeds the whole initrd (Linux sysroot included); grow the ESP to fit.
    size_mb = max(size_mb, os.path.getsize(efi_file) // (1024 * 1024) + 24)

    sector = 512
    total_sectors = size_mb * 1024 * 1024 // sector
    # Leave 1 MiB (2048 sectors) at the start for the MBR/alignment, like a
    # normal partitioned disk.
    part_start = 2048
    part_sectors = total_sectors - part_start
    if part_sectors <= 0:
        sys.exit("Error: size_mb too small")

    out_dir = os.path.dirname(os.path.abspath(out_path)) or "."
    os.makedirs(out_dir, exist_ok=True)

    with tempfile.TemporaryDirectory() as td:
        img = os.path.join(td, "disk.img")
        with open(img, "wb") as f:
            f.truncate(total_sectors * sector)

        # MBR: protective/simple partition table, one entry, type 0xEF (EFI
        # System Partition), CHS fields set to the standard 0xFE/0xFF/0xFF
        # "too large for CHS" filler (same convention mkusbimg.py uses for
        # its MonisFS entry).
        with open(img, "r+b") as f:
            entry = struct.pack(
                "<B3sB3sII",
                0x80,  # bootable, so firmware/BIOSes that check the flag are happy
                b"\xfe\xff\xff",
                0xEF,
                b"\xfe\xff\xff",
                part_start,
                part_sectors,
            )
            f.seek(446)
            f.write(entry)
            f.write(b"\x00" * 16 * 3)  # 3 remaining empty entries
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

        tmp_out = out_path + ".tmp"
        # img lives under a TemporaryDirectory (usually /tmp), which can be a
        # different filesystem/device than out_path -- os.rename/os.replace
        # cannot cross devices, so copy the bytes across instead.
        with open(img, "rb") as src, open(tmp_out, "wb") as dst:
            while True:
                chunk = src.read(4 * 1024 * 1024)
                if not chunk:
                    break
                dst.write(chunk)
        os.replace(tmp_out, out_path)

    print(f"{out_path}: {size_mb} MiB, ESP at LBA {part_start} ({part_sectors} sectors)")


def main() -> None:
    if len(sys.argv) not in (3, 4):
        sys.exit(f"usage: {sys.argv[0]} EFI_FILE OUT.img [SIZE_MB]")
    efi_file, out_path = sys.argv[1], sys.argv[2]
    size_mb = int(sys.argv[3]) if len(sys.argv) == 4 else 48
    mkespimg(efi_file, out_path, size_mb)


if __name__ == "__main__":
    main()
