#!/usr/bin/env python3
"""Read-only extractor for Monis 0x7F /home snapshot (nvdiag.txt, dmesg.log, firefox.log)."""
import io, os, struct, sys, tarfile

DRIVE = sys.argv[1] if len(sys.argv) > 1 else r"\\.\PhysicalDrive2"
OUT_DIR = r"d:\Monis\tulpar_diag"
os.makedirs(OUT_DIR, exist_ok=True)

with open(DRIVE, "rb") as f:
    mbr = f.read(512)
    lba = 0
    for i in range(4):
        ent = mbr[446 + i * 16 : 446 + (i + 1) * 16]
        ptype, p_lba, p_secs = struct.unpack_from("<B3xII", ent, 4)
        if ptype == 0x7F:
            lba = p_lba
            break
    if not lba:
        sys.exit("No Monis 0x7F partition found on " + DRIVE)

    f.seek(lba * 512)
    sb = f.read(512)
    magic, ver, sec_sz, tot_secs, slot_secs = struct.unpack_from("<8sIIQQ", sb, 0)
    print(f"Superblock: magic={magic!r} ver={ver} slot_secs={slot_secs}")

    best = None
    for s in (0, 1):
        base = lba + 1 + s * slot_secs
        f.seek(base * 512)
        hdr = f.read(512)
        smagic, gen, dlen, crc, files, saved_at = struct.unpack_from("<8sQQIIQ", hdr, 0)
        print(f"Slot {s}: magic={smagic!r} gen={gen} len={dlen} files={files}")
        if dlen > 0 and (best is None or gen > best[0]):
            best = (gen, base + 1, dlen)

    if not best:
        sys.exit("No valid snapshot slot found!")

    gen, data_lba, dlen = best
    f.seek(data_lba * 512)
    raw = f.read(dlen)

with tarfile.open(fileobj=io.BytesIO(raw), mode="r:*") as tf:
    names = tf.getnames()
    print("Files in /home snapshot:", names)
    for m in tf.getmembers():
        if not m.isfile():
            continue
        clean = m.name.lstrip("./")
        low = clean.lower()
        in_dirs = ("home/logs/" in clean or "home/prism/" in clean or clean.startswith("logs/") or clean.startswith("prism/")) and m.size < 32 * 1024 * 1024
        is_img = low.endswith((".bmp", ".png", ".jpg", ".jpeg", ".ppm", ".webp"))
        if is_img or in_dirs or any(clean.endswith(s) for s in ("nvdiag.txt", "nvdiag.log", "dmesg.log", "firefox.log", "latest.log", "stderr.log", "launcher.cfg", "gsp_logrm.bin", "gsp_loginit.bin", "wifi.log")):
            data = tf.extractfile(m).read()
            out_p = os.path.join(OUT_DIR, clean.replace("/", "_"))
            open(out_p, "wb").write(data)
            print(f"Extracted {m.name} -> {out_p} ({len(data)} bytes)")
