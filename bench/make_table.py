# SPDX-License-Identifier: MIT
"""Markdown tables from the JSON files of compare.py: the first file gives everything, later files add the 18 kHz
band (music_snr18k), which was added to compare.py after the first run."""
import json, sys
r1 = json.load(open(sys.argv[1]))["results"]
r2 = {}
for extra in sys.argv[2:]:
    r2.update(json.load(open(extra))["results"])
names = ["LXSRC f64 (default)", "LXSRC f32 (default)", "LXSRC f64 short", "LXSRC f64 max", "soxr VHQ", "soxr HQ",
         "ffmpeg soxr p28", "ffmpeg swr default", "torchaudio kaiser_best", "torchaudio default", "resampy kaiser_best",
         "scipy resample_poly", "scipy resample (FFT)"]
def g(n, pair, k, src=None):
    v = (src or r1).get("%s | %s" % (n, pair), {}).get(k)
    return v
def f(v, d=1):
    return "-" if v is None else ("%.*f" % (d, v))
for (a, b) in [("44100->48000", "48000->44100"), ("48000->96000", "96000->48000")]:
    print("\n| Resampler | Music SNR <= 20 kHz, min / mean | <= 18 kHz, min | Tones | +-0.1 dB up to | Alias (%s) | x realtime %s | x realtime %s |" % (b.replace("->", " -> "), a.replace("->", " -> "), b.replace("->", " -> ")))
    print("|---|---:|---:|---:|---:|---:|---:|---:|")
    for n in names:
        m1, mm = g(n, a, "music_snr_db_min"), g(n, a, "music_snr_db_mean")
        m18 = g(n, a, "music_snr18k_db_min", r2) if r2 else None
        mus = "-" if m1 is None else "%s / %s dB" % (f(m1), f(mm))
        print("| %s | %s | %s | %s dB | %s Hz | %s dB | %s | %s |" % (
            n, mus, "-" if m18 is None else f(m18) + " dB", f(g(n, a, "tone_snr_db")), f(g(n, a, "bw_0.1dB_hz"), 0),
            f(g(n, b, "alias_db")), f(g(n, a, "x_realtime"), 0), f(g(n, b, "x_realtime"), 0)))
print("\nSpeed only (same signals):")
for n in ["LXSRC f64 sse2 path", "LXSRC f32 sse2 path", "LXSRC f64 generic C"]:
    print("| %s | %s |" % (n, " | ".join(f(g(n, p, "x_realtime"), 0) for p in ["44100->48000", "48000->44100", "48000->96000", "96000->48000"])))
