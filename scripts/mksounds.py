#!/usr/bin/env python3
"""Generate the Monis "Rail" system sound set (WP-228).

Everything here is synthesised from scratch: soft sine / two-operator FM tones with
exponential envelopes, a little filtered noise, and a gentle feedback echo for warmth.
No sample or melody comes from any other operating system.

Output: rootfs/usr/share/sounds/rail/<name>.wav  (mono, 16-bit, 48 kHz)

Levels: each sound is soft-limited to a -2 dBFS peak and its RMS (over the sounding part)
is brought to about -15.5 dBFS, roughly the loudness of -14 LUFS for short UI material.
Run:  python3 scripts/mksounds.py [outdir]
"""
import math
import os
import random
import struct
import sys
import wave

SR = 48000
random.seed(228)

# ---- primitives -------------------------------------------------------------------------


def env(n, attack, decay_tau, release=0.012):
    """Exponential decay with a short attack and a click-free release (seconds)."""
    a = max(1, int(attack * SR))
    r = max(1, int(release * SR))
    out = []
    for i in range(n):
        v = math.exp(-i / (decay_tau * SR))
        if i < a:
            v *= 0.5 - 0.5 * math.cos(math.pi * i / a)
        if i > n - r:
            v *= max(0.0, (n - i) / r)
        out.append(v)
    return out


def tone(freq, dur, attack=0.006, tau=0.12, fm_ratio=0.0, fm_index=0.0, fm_tau=0.08, vib=0.0, amp=1.0, harm=0.0):
    """A soft bell-ish voice: sine carrier, optional FM whose index decays, optional 2nd partial."""
    n = int(dur * SR)
    e = env(n, attack, tau)
    out = []
    for i in range(n):
        t = i / SR
        idx = fm_index * math.exp(-t / fm_tau)
        m = math.sin(2 * math.pi * freq * fm_ratio * t) * idx if fm_ratio else 0.0
        ph = 2 * math.pi * freq * t + m
        if vib:
            ph += vib * math.sin(2 * math.pi * 5.0 * t)
        s = math.sin(ph)
        if harm:
            s += harm * math.sin(2 * ph)
        out.append(s * e[i] * amp)
    return out


def noise(dur, lp_start, lp_end, amp=1.0, attack=0.002, tau=0.05):
    """Low-passed noise with a sweeping one-pole cutoff (Hz)."""
    n = int(dur * SR)
    e = env(n, attack, tau)
    y = 0.0
    out = []
    for i in range(n):
        fc = lp_start + (lp_end - lp_start) * i / n
        a = 1.0 - math.exp(-2 * math.pi * fc / SR)
        y += a * (random.uniform(-1, 1) - y)
        out.append(y * e[i] * amp)
    return out


def mix_into(dst, src, at):
    start = int(at * SR)
    if start + len(src) > len(dst):
        dst.extend([0.0] * (start + len(src) - len(dst)))
    for i, v in enumerate(src):
        dst[start + i] += v


def echo(x, delay, fb, mix, lp=0.5, tail=0.0):
    """Gentle feedback echo with a darkening filter in the loop (warmth, not a slap)."""
    d = int(delay * SR)
    n = len(x) + int(tail * SR)
    buf = list(x) + [0.0] * (n - len(x))
    # simple multi-tap version (stable and cheap): taps decay geometrically and get duller
    out = list(buf)
    g = mix
    prev = list(buf)
    for k in range(1, 5):
        g *= fb
        sm = []
        yy = 0.0
        for v in prev:
            yy += lp * (v - yy)
            sm.append(yy)
        prev = sm
        off = d * k
        for i in range(len(buf)):
            j = i + off
            if j < n:
                out[j] += g * sm[i]
    return out


def lowpass(x, fc):
    a = 1.0 - math.exp(-2 * math.pi * fc / SR)
    y = 0.0
    out = []
    for v in x:
        y += a * (v - y)
        out.append(y)
    return out


def finish(x, rms_target_db=-15.5, peak_db=-2.0, fade=0.02):
    """Normalise by RMS of the sounding part, soft-limit, fade out, convert to int16."""
    n = len(x)
    thr = max(abs(v) for v in x) * 0.05
    loud = [v for v in x if abs(v) > thr] or x
    rms = math.sqrt(sum(v * v for v in loud) / len(loud))
    g = 10 ** (rms_target_db / 20) / max(rms, 1e-9)
    ceil = 10 ** (peak_db / 20)
    f = int(fade * SR)
    out = []
    for i, v in enumerate(x):
        v *= g
        v = ceil * math.tanh(v / ceil)            # soft limiter: never above the ceiling
        if i > n - f:
            v *= max(0.0, (n - i) / f)
        if i < 24:
            v *= i / 24.0
        out.append(int(round(max(-1.0, min(1.0, v)) * 32767)))
    return out


def note(semi_from_a4):
    return 440.0 * 2 ** (semi_from_a4 / 12.0)


# ---- the sound set ----------------------------------------------------------------------


def s_startup():
    """Calm rising open chord (D major add9 shimmer) that blooms and fades, ~1.9 s."""
    x = []
    for at, semi, vol in [(0.00, -7, 0.9), (0.18, 0, 0.8), (0.40, 5, 0.7), (0.66, 9, 0.6), (0.95, 14, 0.45)]:
        mix_into(x, tone(note(semi), 1.1, tau=0.40, fm_ratio=2.0, fm_index=0.9, fm_tau=0.12, amp=vol, harm=0.12), at)
    return echo(x, 0.19, 0.55, 0.45, lp=0.35)[: int(1.95 * SR)]


def s_unlock():
    x = []
    mix_into(x, tone(note(0), 0.22, tau=0.07, fm_ratio=2.0, fm_index=0.5, fm_tau=0.04, amp=0.8), 0.0)
    mix_into(x, tone(note(7), 0.30, tau=0.10, fm_ratio=2.0, fm_index=0.5, fm_tau=0.05, amp=1.0), 0.09)
    return echo(x, 0.09, 0.5, 0.3, lp=0.4)[: int(0.38 * SR)]


def s_lock():
    x = []
    mix_into(x, tone(note(7), 0.20, tau=0.07, fm_ratio=2.0, fm_index=0.5, fm_tau=0.04, amp=0.8), 0.0)
    mix_into(x, tone(note(0), 0.30, tau=0.10, fm_ratio=2.0, fm_index=0.4, fm_tau=0.05, amp=1.0), 0.09)
    return echo(x, 0.09, 0.5, 0.3, lp=0.4)[: int(0.38 * SR)]


def s_notify():
    x = []
    mix_into(x, tone(note(15), 0.16, tau=0.05, fm_ratio=3.5, fm_index=1.1, fm_tau=0.025, amp=0.8), 0.0)
    mix_into(x, tone(note(22), 0.28, tau=0.09, fm_ratio=3.5, fm_index=1.0, fm_tau=0.03, amp=1.0), 0.11)
    return echo(x, 0.12, 0.5, 0.3, lp=0.4)[: int(0.40 * SR)]


def s_error():
    x = []
    mix_into(x, tone(note(-9), 0.20, tau=0.09, fm_ratio=1.0, fm_index=1.3, fm_tau=0.07, amp=1.0, harm=0.2), 0.0)
    mix_into(x, tone(note(-14), 0.26, tau=0.12, fm_ratio=1.0, fm_index=1.0, fm_tau=0.08, amp=1.0, harm=0.2), 0.14)
    return lowpass(x, 2200)[: int(0.40 * SR)]


def s_tick():
    return tone(note(15), 0.08, attack=0.002, tau=0.014, fm_ratio=2.0, fm_index=0.4, fm_tau=0.01, amp=1.0)


def s_trash():
    x = noise(0.26, 3200, 380, amp=1.0, tau=0.09)
    mix_into(x, tone(note(-21), 0.14, attack=0.003, tau=0.04, amp=0.8), 0.20)
    return x[: int(0.36 * SR)]


def s_usb_in():
    x = []
    mix_into(x, tone(note(10), 0.16, tau=0.06, fm_ratio=2.0, fm_index=0.6, fm_tau=0.04, amp=0.85), 0.0)
    mix_into(x, tone(note(15), 0.24, tau=0.09, fm_ratio=2.0, fm_index=0.5, fm_tau=0.05, amp=1.0), 0.10)
    return echo(x, 0.1, 0.5, 0.25, lp=0.4)[: int(0.36 * SR)]


def s_usb_out():
    x = []
    mix_into(x, tone(note(15), 0.16, tau=0.06, fm_ratio=2.0, fm_index=0.6, fm_tau=0.04, amp=0.85), 0.0)
    mix_into(x, tone(note(10), 0.24, tau=0.09, fm_ratio=2.0, fm_index=0.5, fm_tau=0.05, amp=1.0), 0.10)
    return echo(x, 0.1, 0.5, 0.25, lp=0.4)[: int(0.36 * SR)]


def s_wifi():
    x = []
    for at, semi, vol in [(0.00, 7, 0.75), (0.07, 11, 0.85), (0.14, 14, 1.0)]:
        mix_into(x, tone(note(semi), 0.18, tau=0.07, fm_ratio=2.0, fm_index=0.5, fm_tau=0.04, amp=vol), at)
    return echo(x, 0.1, 0.5, 0.25, lp=0.4)[: int(0.38 * SR)]


def s_shot():
    x = noise(0.05, 7000, 1800, amp=0.9, attack=0.0008, tau=0.012)
    mix_into(x, tone(note(26), 0.10, attack=0.001, tau=0.02, amp=0.5), 0.0)
    mix_into(x, noise(0.06, 5000, 1200, amp=0.7, attack=0.0008, tau=0.014), 0.075)
    return x[: int(0.22 * SR)]


def s_lowbat():
    x = []
    mix_into(x, tone(note(3), 0.13, tau=0.06, fm_ratio=1.0, fm_index=0.8, fm_tau=0.05, amp=1.0), 0.0)
    mix_into(x, tone(note(3), 0.13, tau=0.06, fm_ratio=1.0, fm_index=0.8, fm_tau=0.05, amp=0.85), 0.17)
    mix_into(x, tone(note(-2), 0.20, tau=0.09, fm_ratio=1.0, fm_index=0.6, fm_tau=0.06, amp=0.9), 0.30)
    return lowpass(x, 2600)[: int(0.40 * SR)]


SOUNDS = {
    "startup": s_startup, "unlock": s_unlock, "lock": s_lock, "notify": s_notify, "error": s_error,
    "tick": s_tick, "trash": s_trash, "usb_in": s_usb_in, "usb_out": s_usb_out, "wifi": s_wifi,
    "shot": s_shot, "lowbat": s_lowbat,
}


def main():
    root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(root, "rootfs", "usr", "share", "sounds", "rail")
    os.makedirs(out, exist_ok=True)
    for name, fn in SOUNDS.items():
        pcm = finish(fn())
        path = os.path.join(out, name + ".wav")
        with wave.open(path, "wb") as w:
            w.setnchannels(1)
            w.setsampwidth(2)
            w.setframerate(SR)
            w.writeframes(struct.pack("<%dh" % len(pcm), *pcm))
        pk = max(abs(v) for v in pcm) / 32768
        rms = math.sqrt(sum(v * v for v in pcm) / len(pcm)) / 32768
        print("%-8s %5.0f ms  peak %6.1f dBFS  rms %6.1f dBFS" % (
            name, 1000 * len(pcm) / SR, 20 * math.log10(pk), 20 * math.log10(max(rms, 1e-9))))


if __name__ == "__main__":
    main()
