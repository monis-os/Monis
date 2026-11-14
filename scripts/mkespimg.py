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


def mkespimg(efi_file: str, out_path: str, size_mb: int = 48, payload_file: str = None) -> None:
    if not os.path.isfile(efi_file):
        sys.exit(f"Error: EFI file '{efi_file}' does not exist")
    if payload_file is not None and not os.path.isfile(payload_file):
        sys.exit(f"Error: payload file '{payload_file}' does not exist")

    mib = 1024 * 1024
    pl_mb = (os.path.getsize(payload_file) + mib - 1) // mib if payload_file is not None else 0
    # WP-210: the EFI binary embeds the whole initrd (Linux sysroot included); grow the ESP to fit.
    size_mb = max(size_mb, os.path.getsize(efi_file) // mib + pl_mb + 24)

    sector = 512
    total_sectors = size_mb * mib // sector
    # Leave 1 MiB (2048 sectors) at the start for the MBR/alignment, like a
    # normal partitioned disk.
    part_start = 2048
    pl_sectors = pl_mb * 2048
    esp_sectors = total_sectors - part_start - pl_sectors
    if esp_sectors <= 0:
        sys.exit("Error: size_mb too small")
    pl_start = part_start + esp_sectors

    out_dir = os.path.dirname(os.path.abspath(out_path)) or "."
    os.makedirs(out_dir, exist_ok=True)

    with tempfile.TemporaryDirectory() as td:
        img = os.path.join(td, "disk.img")
        with open(img, "wb") as f:
            # Truncate to the end of the ESP first so mformat sizes FAT32 to esp_sectors exactly.
            f.truncate((part_start + esp_sectors) * sector)

        # MBR: protective/simple partition table, entry 0 = type 0xEF (EFI
        # System Partition), optional entry 1 = type 0x7E (read-only payload),
        # CHS fields set to the standard 0xFE/0xFF/0xFF filler.
        with open(img, "r+b") as f:
            entry = struct.pack(
                "<B3sB3sII",
                0x80,  # bootable, so firmware/BIOSes that check the flag are happy
                b"\xfe\xff\xff",
                0xEF,
                b"\xfe\xff\xff",
                part_start,
                esp_sectors,
            )
            f.seek(446)
            f.write(entry)
            if payload_file is not None:
                pl_entry = struct.pack(
                    "<B3sB3sII",
                    0x00,
                    b"\xfe\xff\xff",
                    0x7E,
                    b"\xfe\xff\xff",
                    pl_start,
                    pl_sectors,
                )
                f.write(pl_entry)
                f.write(b"\x00" * 16 * 2)
            else:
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

        if payload_file is not None:
            with open(img, "r+b") as f:
                f.truncate(total_sectors * sector)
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

    msg = f"{out_path}: {size_mb} MiB, ESP at LBA {part_start} ({esp_sectors} sectors)"
    if payload_file is not None:
        msg += f", payload (0x7E) at LBA {pl_start} ({pl_sectors} sectors)"
    print(msg)


def main() -> None:
    p = argparse.ArgumentParser(description="Build a UEFI ESP disk image (optionally with a 0x7E payload partition)")
    p.add_argument("efi_file", help="Path to BOOTX64.EFI")
    p.add_argument("out_path", help="Output disk image path")
    p.add_argument("size_mb", nargs="?", type=int, default=48, help="Total image size in MiB (default: 48)")
    p.add_argument("--payload", default=None, help="Optional payload image path for type 0x7E partition")
    args = p.parse_args()
    mkespimg(args.efi_file, args.out_path, args.size_mb, args.payload)


if __name__ == "__main__":
    main()
