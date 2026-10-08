#!/usr/bin/env python3
"""wavstat.py <file.wav>: peak/RMS and onset times (s) of the loud regions of a 16-bit WAV (WP-232 capture check)."""
import array, math, sys, wave
w = wave.open(sys.argv[1])
n, ch, sr = w.getnframes(), w.getnchannels(), w.getframerate()
a = array.array("h"); a.frombytes(w.readframes(n))
pk = max(abs(x) for x in a) if a else 0
rms = math.sqrt(sum(x * x for x in a) / max(1, len(a)))
print("%s: %d frames, %d ch, %d Hz, %.2f s, peak %d (%.1f dBFS), rms %.1f" % (sys.argv[1], n, ch, sr, n / sr, pk, 20 * math.log10(max(pk, 1) / 32768), rms))
win = sr // 50                                  # 20 ms windows
env = [max(abs(x) for x in a[i * ch:(i + win) * ch]) for i in range(0, n - win, win)]
on, last = [], -99
for i, e in enumerate(env):
    if e > 300 and i - last > 25:               # silence of > 0.5 s separates events
        on.append(i * win / sr)
    if e > 300:
        last = i
print("onsets (s):", ", ".join("%.3f" % t for t in on))
