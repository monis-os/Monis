#!/usr/bin/env python3
"""mkpayload.py - build the read-only Monis payload image (WP-216) and slim the base initrd.

The payload holds everything big that is not needed to reach the desktop: the Firefox tree,
the Noto CJK font, and large libraries/programs of the Linux sysroot that monis-wayland does
not need. The kernel (kernel/fs/payload.c) mounts it lazily; layout (little endian, all
sections 4 KiB aligned):

  0x0000  "MONPAYLD", u32 version=1, u32 nent, u64 dir_off, u64 dir_len, u64 total
  dir_off nent * (u32 path_off, u32 mode, u64 size, u64 data_off), then NUL-terminated strings
  ...     file data, each file on a 4 KiB boundary

Subcommands:
  build  --out FILE --sysroot DIR --keep ELF.. [--tree /dest=SRC].. [--file /dest=SRC]..
  prune  --rootfs-linux DIR --sysroot DIR --keep ELF..   (removes from the base rootfs the
         sysroot files that `build` puts into the payload)
"""
import argparse
import os
import stat
import struct
import sys

ALIGN = 4096
MIN_SIZE = 1 << 20
LIBDIRS = ["lib/x86_64-linux-gnu", "usr/lib/x86_64-linux-gnu", "lib64", "lib", "usr/lib"]


def needed_and_interp(path):
    """DT_NEEDED sonames and PT_INTERP of an ELF64 file ([] / None if not ELF)."""
    with open(path, "rb") as f:
        d = f.read()
    if d[:4] != b"\x7fELF" or d[4] != 2:
        return [], None
    phoff, = struct.unpack_from("<Q", d, 32)
    phentsize, phnum = struct.unpack_from("<HH", d, 54)
    loads, dyn, interp = [], None, None
    for i in range(phnum):
        t, fl, off, va, pa, fsz, msz, al = struct.unpack_from("<IIQQQQQQ", d, phoff + i * phentsize)
        if t == 1:
            loads.append((va, off, fsz))
        elif t == 2:
            dyn = (off, fsz)
        elif t == 3:
            interp = d[off:off + fsz].split(b"\0")[0].decode()
    if not dyn:
        return [], interp

    def v2o(v):
        for va, off, fsz in loads:
            if va <= v < va + fsz:
                return off + v - va
        return None

    needed, strtab = [], None
    ents = []
    for o in range(dyn[0], dyn[0] + dyn[1], 16):
        tag, val = struct.unpack_from("<qQ", d, o)
        if tag == 0:
            break
        ents.append((tag, val))
        if tag == 5:
            strtab = v2o(val)
    for tag, val in ents:
        if tag == 1 and strtab is not None:
            e = d.index(b"\0", strtab + val)
            needed.append(d[strtab + val:e].decode())
    return needed, interp


def find_lib(sysroot, name):
    for ld in LIBDIRS:
        p = os.path.join(sysroot, ld, name)
        if os.path.lexists(p):
            return p
    return None


def closure(sysroot, roots):
    """Real (symlink-resolved) relative paths of every file the roots need at run time."""
    keep, todo = set(), list(roots)
    sysroot_real = os.path.realpath(sysroot)
    for r in roots:
        real = os.path.realpath(r)
        if real.startswith(sysroot_real):
            keep.add(real)
    while todo:
        p = todo.pop()
        needed, interp = needed_and_interp(p)
        names = []
        if interp:
            ip = os.path.join(sysroot, interp.lstrip("/"))
            if os.path.lexists(ip):
                names.append(ip)
        for n in needed:
            lp = find_lib(sysroot, n)
            if lp:
                names.append(lp)
        for lp in names:
            real = os.path.realpath(lp)
            if real.startswith(sysroot_real) and real not in keep:
                keep.add(real)
                todo.append(real)
    return {os.path.relpath(k, sysroot_real) for k in keep}


def sysroot_moves(sysroot, roots):
    """Relative paths (under the sysroot) of the big regular files that go to the payload."""
    keep = closure(sysroot, roots)
    out = []
    for dp, dns, fns in os.walk(sysroot):
        for fn in fns:
            p = os.path.join(dp, fn)
            if os.path.islink(p):
                continue
            rel = os.path.relpath(p, sysroot)
            if os.path.getsize(p) >= MIN_SIZE and rel not in keep:
                out.append(rel)
    return sorted(out)


def mode_of(path):
    return 0o755 if os.stat(path).st_mode & 0o111 else 0o644


def collect_tree(dest, src, files):
    for dp, dns, fns in os.walk(src):
        dns.sort()
        rel = os.path.relpath(dp, src)
        base = dest if rel == "." else dest + "/" + rel.replace(os.sep, "/")
        if not dns and not fns:
            files.append((base, "dir", None))
        for fn in sorted(fns):
            p = os.path.join(dp, fn)
            tgt = base + "/" + fn
            if os.path.islink(p):
                files.append((tgt, "link", os.readlink(p)))
            else:
                files.append((tgt, "file", p))
        for dn in dns:
            p = os.path.join(dp, dn)
            if os.path.islink(p):
                files.append((base + "/" + dn, "link", os.readlink(p)))


def build(a):
    files = []
    for t in a.tree or []:
        dest, src = t.split("=", 1)
        if os.path.isdir(src):
            collect_tree(dest, src, files)
    for t in a.file or []:
        dest, src = t.split("=", 1)
        if os.path.isfile(src):
            files.append((dest, "file", src))
    if a.sysroot:
        for rel in sysroot_moves(a.sysroot, a.keep):
            files.append(("/linux/" + rel.replace(os.sep, "/"), "file", os.path.join(a.sysroot, rel)))
    if not files:
        sys.exit("mkpayload: nothing to pack")
    files.sort(key=lambda f: f[0])

    strs = bytearray()
    ents = []          # [path_off, mode, size, data_off or str_off, srcpath]
    for path, kind, src in files:
        po = len(strs)
        strs += path.encode() + b"\0"
        if kind == "dir":
            ents.append([po, stat.S_IFDIR | 0o755, 0, 0, None])
        elif kind == "link":
            so = len(strs)
            strs += src.encode() + b"\0"
            ents.append([po, stat.S_IFLNK | 0o777, len(src), so, None])
        else:
            ents.append([po, stat.S_IFREG | mode_of(src), os.path.getsize(src), 0, src])
    nent = len(ents)
    table = nent * 24
    # string offsets are relative to the blob start: shift past the entry table
    for e in ents:
        e[0] += table
        if stat.S_IFMT(e[1]) == stat.S_IFLNK:
            e[3] += table
    dir_len = table + len(strs)
    pos = (ALIGN + dir_len + ALIGN - 1) // ALIGN * ALIGN
    for e in ents:
        if e[4] and e[2]:
            e[3] = pos
            pos += (e[2] + ALIGN - 1) // ALIGN * ALIGN
    total = pos
    blob = b"".join(struct.pack("<IIQQ", e[0], e[1], e[2], e[3]) for e in ents) + bytes(strs)
    with open(a.out, "wb") as o:
        o.write(b"MONPAYLD" + struct.pack("<IIQQQ", 1, nent, ALIGN, dir_len, total))
        o.write(b"\0" * (ALIGN - o.tell()))
        o.write(blob)
        o.write(b"\0" * (-o.tell() % ALIGN))
        for e in ents:
            if e[4] and e[2]:
                assert o.tell() == e[3]
                with open(e[4], "rb") as f:
                    while True:
                        c = f.read(1 << 20)
                        if not c:
                            break
                        o.write(c)
                o.write(b"\0" * (-o.tell() % ALIGN))
        assert o.tell() == total, (o.tell(), total)
    print("  PAYLOAD %s: %d entries, %.1f MiB" % (a.out, nent, total / 1048576))


def prune(a):
    n = 0
    for rel in sysroot_moves(a.sysroot, a.keep):
        p = os.path.join(a.rootfs_linux, rel)
        if os.path.lexists(p):
            os.remove(p)
            n += 1
    print("  PRUNE   %d sysroot files moved to the payload" % n)


def main():
    ap = argparse.ArgumentParser()
    sp = ap.add_subparsers(dest="cmd", required=True)
    b = sp.add_parser("build")
    b.add_argument("--out", required=True)
    b.add_argument("--sysroot")
    b.add_argument("--keep", nargs="*", default=[])
    b.add_argument("--tree", action="append")
    b.add_argument("--file", action="append")
    p = sp.add_parser("prune")
    p.add_argument("--rootfs-linux", required=True)
    p.add_argument("--sysroot", required=True)
    p.add_argument("--keep", nargs="*", default=[])
    a = ap.parse_args()
    (build if a.cmd == "build" else prune)(a)


if __name__ == "__main__":
    main()
