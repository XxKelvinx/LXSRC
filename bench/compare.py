# SPDX-License-Identifier: MIT
"""Compare LXSRC with other resamplers: accuracy and single-thread speed, all in RAM.

    python bench/compare.py [--music DIR] [--clips N] [--out bench/results/compare.json]

--music DIR: directory with sub-directories that each hold ref.f32 (raw 48 kHz stereo float32, interleaved).
             Without it only the synthetic tests run.
Run it pinned to one core for the speed numbers, e.g. on Windows:
    start /wait /b /affinity 1000 python bench/compare.py --music ...

Nothing is written except the result file. LXSRC is loaded from build/f64 and build/f32 (make shared).
"LXSRC f64 max64" is the profile "max 64 bit" (LXSRC 1.2): 64-bit input and output; the synthetic tests feed it
float64 signals (the music clips are float32 sources for every candidate).

Metrics
  music SNR <= 20 kHz : output vs. the ideal band-limited resampling of the whole clip (one big FFT in float64,
                        brick wall at the lower Nyquist), compared on the interior (1 s skipped at both ends), error
                        and signal energy counted only up to 20 kHz (Hann-windowed spectrum). Best integer lag in
                        +-64 samples is applied first; the lag is reported.
  music SNR <= 18 kHz : the same, counted only up to 18 kHz (inside every passband of the candidates).
  tones SNR           : six tones up to 0.79 * min(fs)/2 (17.5 kHz at 44.1 kHz), vs. analytic tones.
  bandwidth           : highest frequency up to which the gain stays within +-0.1 dB (81 tones, 0.8 .. 1.0 Nyquist).
  alias residue       : downsampling only; tones between the output and the input Nyquist, output power relative
                        to input power.
  speed               : times realtime for a 60 s stereo signal, resampling call only, best of several runs.
"""
import argparse, ctypes, json, os, platform, subprocess, sys, time
for _v in ("OMP_NUM_THREADS", "OPENBLAS_NUM_THREADS", "MKL_NUM_THREADS", "NUMBA_NUM_THREADS"):
    os.environ[_v] = "1"                     # every library single-threaded (and no spinning when pinned to one core)
import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# ---------------------------------------------------------------- LXSRC via ctypes
class LxCfg(ctypes.Structure):
    _fields_ = [("passband_hz", ctypes.c_double), ("guard_ms", ctypes.c_double), ("core_out", ctypes.c_long)]

def load_lxsrc(prec):
    name = "lxsrc.dll" if os.name == "nt" else "liblxsrc.so"
    lib = ctypes.CDLL(os.path.join(ROOT, "build", prec, name))
    fp = ctypes.POINTER(ctypes.c_float)
    lib.lxsrc_offline.argtypes = [ctypes.c_long, ctypes.c_long, ctypes.POINTER(LxCfg), fp, ctypes.c_long, fp, ctypes.c_int]
    lib.lxsrc_offline.restype = ctypes.c_long
    lib.lxsrc_create.argtypes = [ctypes.c_long, ctypes.c_long, ctypes.POINTER(LxCfg)]
    lib.lxsrc_create.restype = ctypes.c_void_p
    lib.lxsrc_destroy.argtypes = [ctypes.c_void_p]
    lib.lxsrc_push.argtypes = [ctypes.c_void_p, fp, ctypes.c_long, fp]
    lib.lxsrc_push.restype = ctypes.c_long
    lib.lxsrc_max_out.argtypes = [ctypes.c_void_p, ctypes.c_long]
    lib.lxsrc_max_out.restype = ctypes.c_long
    lib.lxsrc_set_cpu_by_name.argtypes = [ctypes.c_char_p]
    lib.lxsrc_cpu_active.restype = ctypes.c_int
    lib.lxsrc_cpu_name.restype = ctypes.c_char_p
    lib.lxsrc_build_info.restype = ctypes.c_char_p
    if hasattr(lib, "lxsrc_offline_f64_f64"):           # LXSRC >= 1.2
        dp = ctypes.POINTER(ctypes.c_double)
        lib.lxsrc_offline_f64_f64.argtypes = [ctypes.c_long, ctypes.c_long, ctypes.c_int, dp, ctypes.c_long, dp, ctypes.c_int]
        lib.lxsrc_offline_f64_f64.restype = ctypes.c_long
        lib.lxsrc_offline_f64.argtypes = [ctypes.c_long, ctypes.c_long, ctypes.POINTER(LxCfg), dp, ctypes.c_long, fp, ctypes.c_int]
        lib.lxsrc_offline_f64.restype = ctypes.c_long
        lib.lxsrc_create_profile.argtypes = [ctypes.c_long, ctypes.c_long, ctypes.c_int]
        lib.lxsrc_create_profile.restype = ctypes.c_void_p
        lib.lxsrc_push_f64_f64.argtypes = [ctypes.c_void_p, dp, ctypes.c_long, dp]
        lib.lxsrc_push_f64_f64.restype = ctypes.c_long
        lib.lxsrc_flush_f64.argtypes = [ctypes.c_void_p, dp]
        lib.lxsrc_flush_f64.restype = ctypes.c_long
    return lib

LXSRC_PROFILE_MAX64 = 3

def lx_cfg(fi, fo, mode):
    c = LxCfg(0.0, 0.0, 0)
    fn = 0.5 * min(fi, fo)
    if mode == "short":
        c.passband_hz = min(fn - 1050, 21000); c.core_out = 1024
    elif mode == "max":
        c.passband_hz = fn - 40
    return c

def lx_resampler(lib, mode="default", threads=1, cpu="auto"):
    if mode == "max64":                                  # 64-bit in and out
        def run64(x, fi, fo):
            lib.lxsrc_set_cpu_by_name(cpu.encode())
            x = np.ascontiguousarray(x, dtype=np.float64)
            n = x.shape[0]
            y = np.empty((n * fo // fi, 2), dtype=np.float64)
            dp = ctypes.POINTER(ctypes.c_double)
            m = lib.lxsrc_offline_f64_f64(fi, fo, LXSRC_PROFILE_MAX64, x.ctypes.data_as(dp), n, y.ctypes.data_as(dp), threads)
            assert m == y.shape[0], m
            return y
        run64.f64 = True
        return run64
    def run(x, fi, fo):
        lib.lxsrc_set_cpu_by_name(cpu.encode())
        x = np.ascontiguousarray(x, dtype=np.float32)
        n = x.shape[0]
        y = np.empty((n * fo // fi, 2), dtype=np.float32)
        c = lx_cfg(fi, fo, mode)
        fp = ctypes.POINTER(ctypes.c_float)
        m = lib.lxsrc_offline(fi, fo, ctypes.byref(c), x.ctypes.data_as(fp), n, y.ctypes.data_as(fp), threads)
        assert m == y.shape[0]
        return y
    return run

# ---------------------------------------------------------------- other resamplers
def soxr_resampler(q):
    import soxr
    return lambda x, fi, fo: soxr.resample(x, fi, fo, quality=q)

def poly_resampler():
    from scipy import signal
    from math import gcd
    def run(x, fi, fo):
        g = gcd(fi, fo)
        return signal.resample_poly(x, fo // g, fi // g, axis=0).astype(np.float32)
    return run

def fft_resampler():
    from scipy import signal
    return lambda x, fi, fo: signal.resample(x, x.shape[0] * fo // fi, axis=0).astype(np.float32)

def resampy_resampler(flt):
    import resampy
    return lambda x, fi, fo: resampy.resample(x, fi, fo, axis=0, filter=flt).astype(np.float32)

def torch_resampler(best):
    import torch, torchaudio.functional as F
    torch.set_num_threads(1)
    def run(x, fi, fo):
        t = torch.from_numpy(np.ascontiguousarray(x.T))
        if best:   # parameters of librosa/resampy "kaiser_best"
            y = F.resample(t, fi, fo, lowpass_filter_width=64, rolloff=0.9475, resampling_method="sinc_interp_kaiser", beta=14.769656459379492)
        else:
            y = F.resample(t, fi, fo)
        return y.numpy().T.astype(np.float32)
    return run

def ffmpeg_resampler(af):
    def run(x, fi, fo):
        cmd = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-f", "f32le", "-ar", str(fi), "-ac", "2", "-i", "pipe:0",
               "-af", af.format(fo=fo), "-f", "f32le", "-ar", str(fo), "-ac", "2", "pipe:1"]
        r = subprocess.run(cmd, input=np.ascontiguousarray(x, dtype=np.float32).tobytes(), capture_output=True, check=True)
        return np.frombuffer(r.stdout, dtype=np.float32).reshape(-1, 2)
    return run

# ---------------------------------------------------------------- references and metrics
def ideal(x, fi, fo):
    """Ideal band-limited resampling of a periodic signal: one FFT over the whole clip, float64."""
    n = x.shape[0]; m = n * fo // fi
    assert n * fo % fi == 0
    X = np.fft.rfft(x.astype(np.float64), axis=0)
    k = min(n, m) // 2                       # bins 0 .. k-1 kept, Nyquist bin dropped
    Y = np.zeros((m // 2 + 1, x.shape[1]), dtype=complex)
    Y[:k] = X[:k]
    return np.fft.irfft(Y, m, axis=0) * (m / n)

def best_lag(y, ref, maxlag=64):
    a = ref[maxlag:-maxlag, 0]
    best, bl = None, 0
    n = min(len(y), len(ref))
    for lag in range(-maxlag, maxlag + 1):
        b = y[maxlag + lag: maxlag + lag + len(a), 0]
        if len(b) < len(a):
            continue
        e = np.sum((b - a) ** 2)
        if best is None or e < best:
            best, bl = e, lag
    return bl

def snr_band(y, ref, fo, skip, fmax=(20000.0, 18000.0)):
    lag = best_lag(y, ref)
    n = min(len(ref), len(y) - max(lag, 0))
    r = ref[skip:n - skip]
    o = y[skip + lag:n - skip + lag].astype(np.float64)
    w = np.hanning(len(r))[:, None]
    R = np.fft.rfft(r * w, axis=0); E = np.fft.rfft((o - r) * w, axis=0)
    f = np.fft.rfftfreq(len(r), 1.0 / fo)
    out = []
    for fm in fmax:
        sel = f <= fm
        out.append(10 * np.log10(np.sum(np.abs(R[sel]) ** 2) / max(np.sum(np.abs(E[sel]) ** 2), 1e-300)))
    return out, lag

def tones(n, fs, freqs, amps, phase_l, phase_r):
    t = np.arange(n, dtype=np.float64) / fs
    l = sum(a * np.sin(2 * np.pi * f * t + 0.3 * i * phase_l) for i, (f, a) in enumerate(zip(freqs, amps)))
    r = sum(a * np.cos(2 * np.pi * f * t + 0.7 * i * phase_r) for i, (f, a) in enumerate(zip(freqs, amps)))
    return np.stack([l, r], axis=1)

def tone_test(run, fi, fo):
    fp = 0.8 * 0.5 * min(fi, fo)             # tones up to 0.79 * Nyquist (17.5 kHz at 44.1 kHz): inside every passband
    rel = [0.0123, 0.137, 0.3101, 0.4719, 0.8311, 0.9917]
    amp = [0.2, 0.15, 0.12, 0.1, 0.1, 0.08]
    fr = [r * fp for r in rel]
    n = fi * 4
    x = tones(n, fi, fr, amp, 1, 1)
    if not getattr(run, "f64", False):
        x = x.astype(np.float32)
    y = run(x, fi, fo)
    ref = tones(n * fo // fi, fo, fr, amp, 1, 1)
    skip = fo // 4
    lag = best_lag(y, ref)
    m = min(len(ref), len(y) - max(lag, 0))
    e = y[skip + lag:m - skip + lag].astype(np.float64) - ref[skip:m - skip]
    snr = 10 * np.log10(np.sum(ref[skip:m - skip] ** 2) / max(np.sum(e ** 2), 1e-300))
    alias = None
    if fo < fi:
        fo2, fi2 = fo / 2, fi / 2
        fa = [fo2 + 0.05 * (fi2 - fo2) + 3, fo2 + 0.5 * (fi2 - fo2), fo2 + 0.95 * (fi2 - fo2)]
        t = np.arange(n) / fi
        s = sum(0.25 * np.sin(2 * np.pi * f * t + i) for i, f in enumerate(fa))
        xa = np.stack([s, s], axis=1)
        if not getattr(run, "f64", False):
            xa = xa.astype(np.float32)
        ya = run(xa, fi, fo)[skip:-skip].astype(np.float64)
        alias = 10 * np.log10(np.mean(ya ** 2) / (3 * 0.25 ** 2 / 2) + 1e-30)
    return snr, lag, alias

def bandwidth(run, fi, fo, tol_db=0.1):
    """Highest frequency up to which the gain stays within +-tol_db: 81 tones from 0.80 to 1.0 * min Nyquist,
    amplitudes by least squares on the interior."""
    fn = 0.5 * min(fi, fo)
    fr = np.linspace(0.80 * fn, 0.9999 * fn, 81)
    n = fi * 4
    t = np.arange(n) / fi
    rng = np.random.default_rng(5); ph = rng.uniform(0, 2 * np.pi, len(fr))
    s = sum(np.sin(2 * np.pi * f * t + p) for f, p in zip(fr, ph)) * (0.9 / len(fr))
    xs = np.stack([s, s], axis=1)
    y = run(xs if getattr(run, "f64", False) else xs.astype(np.float32), fi, fo)[:, 0].astype(np.float64)
    skip = fo // 2
    to = np.arange(skip, len(y) - skip) / fo
    A = np.concatenate([np.sin(2 * np.pi * np.outer(to, fr)), np.cos(2 * np.pi * np.outer(to, fr))], axis=1)
    c, *_ = np.linalg.lstsq(A, y[skip:len(y) - skip], rcond=None)
    k = len(fr); g = np.hypot(c[:k], c[k:]) / (0.9 / k)
    gdb = 20 * np.log10(np.maximum(g, 1e-12))
    ok = np.abs(gdb) <= tol_db
    bw = 0.0
    for f, o in zip(fr, ok):
        if not o:
            break
        bw = f
    return float(bw)

def speed(run, x, fi, fo, reps):
    run(x[: fi * 2], fi, fo)                 # warm-up (JIT, plans, page faults)
    best = 1e30
    for _ in range(reps):
        t0 = time.perf_counter(); run(x, fi, fo); t = time.perf_counter() - t0
        best = min(best, t)
    return (x.shape[0] / fi) / best

def _latency(push, fi, fo, chunk_ms=1):
    """Streaming with 1 ms chunks: an impulse goes in at 1 s; latency = input fed when the output peak came out,
    minus the impulse time. Includes block buffering, which is what a live user sees."""
    ch = fi * chunk_ms // 1000
    x = np.zeros((fi * 4, 2), dtype=np.float32); t0 = fi
    x[t0] = 1.0
    fed, outs, when = 0, [], []
    while fed < len(x):
        y = push(np.ascontiguousarray(x[fed:fed + ch])); fed += ch
        outs.append(y[:, 0].copy()); when.append(np.full(len(y), fed))
    o = np.concatenate(outs); w = np.concatenate(when)
    return 1000.0 * (w[int(np.argmax(np.abs(o)))] - t0) / fi

def stream_latency_lxsrc(lib, fi, fo, mode):
    if mode == "max64":
        s = lib.lxsrc_create_profile(fi, fo, LXSRC_PROFILE_MAX64)
        dp = ctypes.POINTER(ctypes.c_double)
        out = np.empty((lib.lxsrc_max_out(s, fi), 2), dtype=np.float64)
        def push64(blk):
            b = np.ascontiguousarray(blk, dtype=np.float64)
            g = lib.lxsrc_push_f64_f64(s, b.ctypes.data_as(dp), len(b), out.ctypes.data_as(dp))
            return out[:g].copy()
        try:
            return _latency(push64, fi, fo)
        finally:
            lib.lxsrc_destroy(s)
    c = lx_cfg(fi, fo, mode)
    s = lib.lxsrc_create(fi, fo, ctypes.byref(c))
    fp = ctypes.POINTER(ctypes.c_float)
    out = np.empty((lib.lxsrc_max_out(s, fi), 2), dtype=np.float32)
    def push(blk):
        g = lib.lxsrc_push(s, blk.ctypes.data_as(fp), len(blk), out.ctypes.data_as(fp))
        return out[:g].copy()
    try:
        return _latency(push, fi, fo)
    finally:
        lib.lxsrc_destroy(s)

def stream_latency_soxr(q, fi, fo):
    import soxr
    st = soxr.ResampleStream(fi, fo, 2, dtype="float32", quality=q)
    return _latency(lambda blk: st.resample_chunk(blk), fi, fo)

# ---------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--music", default=None)
    ap.add_argument("--clips", type=int, default=10)
    ap.add_argument("--out", default=os.path.join(ROOT, "bench", "results", "compare.json"))
    ap.add_argument("--only", default=None, help="comma-separated resampler names")
    ap.add_argument("--threads", type=int, default=0, help="also time LXSRC with this many threads")
    a = ap.parse_args()

    lx64, lx32 = load_lxsrc("f64"), load_lxsrc("f32")
    auto = lx64.lxsrc_cpu_name(lx64.lxsrc_cpu_active()).decode()
    R = {
        "LXSRC f64 (default)": lx_resampler(lx64),
        "LXSRC f32 (default)": lx_resampler(lx32),
        "LXSRC f64 short": lx_resampler(lx64, "short"),
        "LXSRC f64 max": lx_resampler(lx64, "max"),
        "LXSRC f64 max64": lx_resampler(lx64, "max64"),
        "LXSRC f64 sse2 path": lx_resampler(lx64, cpu="sse2"),
        "LXSRC f32 sse2 path": lx_resampler(lx32, cpu="sse2"),
        "LXSRC f64 generic C": lx_resampler(lx64, cpu="generic"),
        "soxr VHQ": soxr_resampler("VHQ"),
        "soxr HQ": soxr_resampler("HQ"),
        "scipy resample_poly": poly_resampler(),
        "scipy resample (FFT)": fft_resampler(),
        "resampy kaiser_best": resampy_resampler("kaiser_best"),
        "torchaudio kaiser_best": torch_resampler(True),
        "torchaudio default": torch_resampler(False),
        "ffmpeg soxr p28": ffmpeg_resampler("aresample={fo}:resampler=soxr:precision=28"),
        "ffmpeg swr default": ffmpeg_resampler("aresample={fo}"),
    }
    if a.threads > 1:
        R["LXSRC f64 %d threads" % a.threads] = lx_resampler(lx64, threads=a.threads)
        R["LXSRC f32 %d threads" % a.threads] = lx_resampler(lx32, threads=a.threads)
    if a.only:
        keep = a.only.replace("_", " ").split(",")
        R = {k: v for k, v in R.items() if any(s in k for s in keep)}
    speed_only = lambda k: "sse2 path" in k or "generic C" in k or "threads" in k
    pairs = [(44100, 48000), (48000, 44100), (48000, 96000), (96000, 48000)]

    # music clips, 48 kHz stereo; other source rates made by ideal resampling (in RAM)
    clips48 = []
    if a.music:
        for d in sorted(os.listdir(a.music))[: a.clips]:
            p = os.path.join(a.music, d, "ref.f32")
            if os.path.isfile(p):
                x = np.fromfile(p, dtype=np.float32).reshape(-1, 2)
                x = x[: (len(x) // 48000) * 48000]
                clips48.append(x)
    src = {}
    for fi in sorted({p[0] for p in pairs}):
        src[fi] = [c if fi == 48000 else ideal(c, 48000, fi).astype(np.float32) for c in clips48]

    # speed signal: 60 s at each source rate (three clips back to back, or synthetic noise + tones)
    rng = np.random.default_rng(1)
    def speed_signal(fi):
        if clips48:
            return np.ascontiguousarray(np.concatenate(src[fi][:3], axis=0)[: fi * 60])
        t = np.arange(fi * 60) / fi
        s = 0.3 * np.sin(2 * np.pi * 997 * t) + 0.01 * rng.standard_normal(len(t))
        return np.stack([s, 0.5 * s], axis=1).astype(np.float32)

    res = {"machine": platform.processor() or platform.machine(), "python": sys.version.split()[0],
           "lxsrc": lx64.lxsrc_build_info().decode(), "lxsrc_auto_path": auto,
           "numpy": np.__version__, "clips": len(clips48), "results": {}}
    try:
        import scipy, soxr, resampy, torch, torchaudio
        res.update(scipy=scipy.__version__, soxr=soxr.__version__, libsoxr=getattr(soxr, "__libsoxr_version__", "?"),
                   resampy=resampy.__version__, torch=torch.__version__, torchaudio=torchaudio.__version__)
        res["ffmpeg"] = subprocess.run(["ffmpeg", "-hide_banner", "-version"], capture_output=True, text=True).stdout.split("\n")[0]
    except Exception as e:  # noqa
        res["version_error"] = str(e)

    for name, run in R.items():
        for fi, fo in pairs:
            key = "%s | %d->%d" % (name, fi, fo)
            r = {}
            try:
                if not speed_only(name):
                    if clips48 and "FFT" not in name:
                        snrs, snrs18, lags = [], [], []
                        for x in src[fi]:
                            y = run(x, fi, fo)
                            (s_, s18), l_ = snr_band(y, ideal(x, fi, fo), fo, fo)
                            snrs.append(s_); snrs18.append(s18); lags.append(l_)
                        r["music_snr_db_min"] = float(np.min(snrs)); r["music_snr_db_mean"] = float(np.mean(snrs))
                        r["music_snr18k_db_min"] = float(np.min(snrs18)); r["music_snr18k_db_mean"] = float(np.mean(snrs18))
                        r["lag"] = sorted(set(lags))
                    t_snr, t_lag, alias = tone_test(run, fi, fo)
                    r["tone_snr_db"] = float(t_snr); r["tone_lag"] = int(t_lag)
                    if alias is not None:
                        r["alias_db"] = float(alias)
                    r["bw_0.1dB_hz"] = bandwidth(run, fi, fo)
                slow = any(s in name for s in ("resampy", "torchaudio", "ffmpeg", "resample_poly", "FFT"))
                r["x_realtime"] = speed(run, speed_signal(fi), fi, fo, 3 if slow else 7)
            except Exception as e:  # noqa
                r["error"] = repr(e)
            res["results"][key] = r
            print(key, {k: (round(v, 1) if isinstance(v, float) else v) for k, v in r.items()}, flush=True)
    if a.music:
        for fi, fo in pairs:
            try:
                res.setdefault("latency_ms", {})["LXSRC default %d->%d" % (fi, fo)] = stream_latency_lxsrc(lx64, fi, fo, "default")
                res["latency_ms"]["LXSRC short %d->%d" % (fi, fo)] = stream_latency_lxsrc(lx64, fi, fo, "short")
                res["latency_ms"]["LXSRC max64 %d->%d" % (fi, fo)] = stream_latency_lxsrc(lx64, fi, fo, "max64")
                res["latency_ms"]["soxr HQ %d->%d" % (fi, fo)] = stream_latency_soxr("HQ", fi, fo)
                res["latency_ms"]["soxr VHQ %d->%d" % (fi, fo)] = stream_latency_soxr("VHQ", fi, fo)
            except Exception as e:  # noqa
                res.setdefault("latency_ms", {})["error"] = repr(e)
        res["latency_ms"] = {k: float(v) for k, v in res["latency_ms"].items() if v is not None}
        print("latency", res.get("latency_ms"))
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    with open(a.out, "w") as f:
        json.dump(res, f, indent=1)

if __name__ == "__main__":
    main()
