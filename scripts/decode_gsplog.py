#!/usr/bin/env python3
"""Decode a GSP-RM LibOS log buffer (gsp_logrm.bin / gsp_loginit.bin from the Monis
data partition, see scripts/read_usb_diag.py).

Buffer layout (our dump code + libos log layout):
    qword 0           put (write position)
    qwords 1..N       PTE array (65 qwords for LOGRM, 17 for LOGINIT); the log data
                      starts right after it (0x208 / 0x88 bytes into the buffer)
    then records      [metadata VA][timestamp][arg0..argN-1]   (all u64)
The metadata VA points to (24 bytes, in the unstripped RM ELF's logging section):
    struct { u64 filename; u64 format; u32 lineNumber; u8 argumentCount; u8 printLevel; }

IMPORTANT: the firmware we ship (third_party/nvidia-fw/*/gsp/gsp-535.113.01.bin) is the
stripped image. Its loadable segments end at 0x5726000+0x1000 and contain NO logging
section, while the metadata VAs seen on hardware (0x592c198, 0x612ccc8, ...) lie above
that. So the strings cannot be resolved from the shipped firmware. Pass --elf with any
ELF/binary that does carry the logging section (NVIDIA's gsp_log_*.bin, or the
unstripped RM ELF) to get file:line + formatted text. Without it the decoder still
reconstructs the record boundaries heuristically and prints
    meta=<VA> ts=<ticks> args=[...]
(record start = a qword in the metadata VA window followed by a non-decreasing,
plausible timestamp; the metadata struct stride is 0x18, which also shows up in the data).

usage: decode_gsplog.py <buffer.bin> [--kind rm|init] [--elf FILE] [--base-va 0xNNN]
       decode_gsplog.py --selftest
"""
import argparse
import re
import struct
import sys

PTE_QWORDS = {"rm": 65, "init": 17}
META_LO, META_HI = 0x4000000, 0x20000000      # plausible metadata VA window (heuristic)


class Mem:
    """Virtual address -> bytes, from ELF PT_LOAD/sections (also looks inside .fwimage)."""

    def __init__(self):
        self.regions = []   # (va, bytes)

    def add(self, va, data):
        self.regions.append((va, data))

    def read(self, va, n):
        for base, data in self.regions:
            if base <= va and va + n <= base + len(data):
                return data[va - base:va - base + n]
        return None

    def cstr(self, va, limit=512):
        for base, data in self.regions:
            if base <= va < base + len(data):
                end = data.find(b"\0", va - base, va - base + limit)
                if end < 0:
                    end = min(len(data), va - base + limit)
                return data[va - base:end].decode("utf-8", "replace")
        return None

    @classmethod
    def from_elf(cls, blob):
        m = cls()
        cls._load(m, blob)
        return m

    @staticmethod
    def _load(m, e):
        if e[:4] != b"\x7fELF":
            return
        shoff = struct.unpack_from("<Q", e, 0x28)[0]
        shentsize, shnum, shstrndx = struct.unpack_from("<HHH", e, 0x3A)
        if not shoff or not shnum:
            return
        secs = [struct.unpack_from("<IIQQQQ", e, shoff + i * shentsize) for i in range(shnum)]
        stro = secs[shstrndx][4]
        for nm, ty, fl, addr, off, sz in secs:
            name = e[stro + nm:e.index(b"\0", stro + nm)].decode()
            if name == ".fwimage":
                Mem._load(m, e[off:off + sz])      # inner RISC-V ELF
            elif ty == 1 and sz and (addr or "log" in name.lower()):
                m.add(addr, e[off:off + sz])


def render(fmt, args):
    """printf-style render of a libos format string; args are u64 values."""
    out, ai = [], 0

    def repl(mo):
        nonlocal ai
        conv = mo.group(2)
        if conv == "%":
            return "%"
        v = args[ai] if ai < len(args) else 0
        ai += 1
        flags = mo.group(1)
        if conv in "di":
            if v >= 1 << 63:
                v -= 1 << 64
            return ("%" + flags + "d") % v
        if conv in "uxXo":
            return ("%" + flags + ("d" if conv == "u" else conv)) % v
        if conv == "p":
            return "0x%x" % v
        if conv == "c":
            return chr(v & 0xFF)
        if conv == "s":
            return "<str@0x%x>" % v
        return "0x%x" % v
    return re.sub(r"%([-+ #0]*[\d.*]*)(?:hh|h|ll|l|z|j|t)?([diuoxXcspeEfgG%])", repl, fmt)


def decode(buf, kind="rm", mem=None):
    q = struct.unpack_from("<%dQ" % (len(buf) // 8), buf)
    pte = PTE_QWORDS[kind]
    put = q[0]
    lines = ["# put=0x%x (%d) pte_qwords=%d data_off=0x%x" % (put, put, pte, (1 + pte) * 8)]
    i = 1 + pte
    while i < len(q) and q[i] == 0:
        i += 1
    last = len(q) - 1
    while last > i and q[last] == 0:
        last -= 1
    ts_prev = 0
    starts = []
    j = i
    while j <= last - 1:
        if META_LO <= q[j] < META_HI and q[j + 1] >= ts_prev and q[j + 1] - ts_prev < (1 << 40) \
                and q[j + 1] > 0xFFFFFF:
            starts.append(j)
            ts_prev = q[j + 1]
            j += 2
        else:
            j += 1
    for k, s in enumerate(starts):
        e = starts[k + 1] if k + 1 < len(starts) else last + 1
        meta, ts, args = q[s], q[s + 1], list(q[s + 2:e])
        text = None
        md = mem.read(meta, 24) if mem else None
        if md:
            fn_va, fmt_va, line, argc, lvl = struct.unpack("<QQIBB", md[:22])
            fn = mem.cstr(fn_va) or "?"
            fmt = mem.cstr(fmt_va)
            args = args[:argc] if argc <= len(args) else args
            body = render(fmt, args) if fmt is not None else "(format unresolved)"
            text = "%s:%d [L%d] %s" % (fn.split("/")[-1], line, lvl, body)
        if text is None:
            text = "meta=0x%x args=[%s]" % (meta, " ".join("%x" % a for a in args))
        lines.append("%12d %s" % (ts, text))
    lines.append("# records=%d (data qwords %d..%d)" % (len(starts), i, last))
    return "\n".join(lines)


def selftest():
    # synthetic firmware memory with one metadata struct + strings
    mem = Mem()
    strs = b"src/foo.c\0hello %s code=0x%x n=%d\0"
    mem.add(0x5000000, strs)
    fn_va, fmt_va = 0x5000000, 0x5000000 + len(b"src/foo.c\0")
    meta = struct.pack("<QQIBB", fn_va, fmt_va, 123, 2, 3) + b"\0\0"
    mem.add(0x6000000, meta + meta)
    pte = [0] * 17
    recs = [0x6000000, 0x1_0000_0100, 0x5000000, 0xDEAD, 0x6000018, 0x1_0000_0200, 0, 5]
    # record 2 uses the same struct at +0x18 (== meta copy), args: 0, 5 -> but arg0 %s unresolved
    buf = struct.pack("<%dQ" % (1 + 17 + len(recs) + 4), 0x20, *pte, *recs, 0, 0, 0, 0)
    out = decode(buf, "init", mem)
    print(out)
    assert "foo.c:123" in out and "code=0xdead" in out, out
    out2 = decode(buf, "init", None)
    assert "meta=0x6000000" in out2 and "meta=0x6000018" in out2, out2
    # real LOGINIT sample from tulpar_diag (first qwords after the PTE array)
    sample = [0x612ccc8, 0x424db9640, 0x612cce0, 0x424dbef40, 0x176500000, 0x1765fffff,
              0x6000000000000000, 0x60000000000fffff, 0x612ccf8, 0x424dc13c0, 0x176500000,
              0x1765fffff, 0x7000000000000000, 0x70000000000fffff, 0x612cd10, 0x424dc1e60]
    b = struct.pack("<%dQ" % (18 + len(sample)), 0x116, *([0] * 17), *sample)
    out3 = decode(b, "init", None)
    print(out3)
    assert out3.count("meta=") == 4, out3
    print("selftest OK")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("buf", nargs="?")
    ap.add_argument("--kind", choices=("rm", "init"))
    ap.add_argument("--elf")
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        return selftest()
    if not a.buf:
        ap.error("buffer file required")
    kind = a.kind or ("init" if "init" in a.buf.lower() else "rm")
    mem = Mem.from_elf(open(a.elf, "rb").read()) if a.elf else None
    print(decode(open(a.buf, "rb").read(), kind, mem))


if __name__ == "__main__":
    main()
