"""Builds (once per source and CPU) and loads host_kernels.cpp, the native host half of a fused layer.

    python host_kernels.py      # check it against the torch code of plamo3_hybrid.py, on random data
"""

import ctypes
import hashlib
import os
import platform
import subprocess
import tempfile

import numpy as np

P = ctypes.c_void_p
I32 = ctypes.c_int32


class AttArgs(ctypes.Structure):
    _fields_ = [(k, P) for k in ("qkv", "scale", "nq", "nk", "cos", "sin", "K", "V", "slot", "pos", "out")] + [
        (k, I32) for k in ("n", "rows", "cores", "nh", "nkv", "hd", "ctx")] + [("lo", ctypes.c_float)]


def build(name, flags=()):
    """name.cpp as a shared library, built once per source (None: no compiler)."""
    src = os.path.join(os.path.dirname(os.path.abspath(__file__)), name + ".cpp")
    key = hashlib.sha256(open(src, "rb").read() + platform.machine().encode()).hexdigest()[:16]
    d = os.path.join(os.environ.get("XDG_CACHE_HOME", os.path.expanduser("~/.cache")), "nfcxx-metis")
    so = os.path.join(d, f"{name}-{key}.so")
    if not os.path.exists(so):
        os.makedirs(d, exist_ok=True)
        fd, tmp = tempfile.mkstemp(suffix=".so", dir=d)
        os.close(fd)
        cmd = [os.environ.get("CXX", "g++"), "-O3", "-std=c++17", *flags, "-shared", "-fPIC", "-pthread", src, "-o",
               tmp, "-ldl"]
        try:
            subprocess.run(cmd, check=True)
        except (OSError, subprocess.CalledProcessError) as e:
            os.unlink(tmp)
            print(f"{name}: not built ({e})", flush=True)
            return None
        os.replace(tmp, so)
    return ctypes.CDLL(so)


def load(threads):
    """The library with `threads` worker threads besides the callers, or None (no AVX2 / F16C, or no compiler)."""
    try:
        flags = open("/proc/cpuinfo").read().split("flags", 1)[1].split("\n", 1)[0].split()
    except (OSError, IndexError):
        return None
    if not {"avx2", "fma", "f16c"} <= set(flags):
        return None
    lib = build("host_kernels", ("-mavx2", "-mfma", "-mf16c"))
    if lib is None:
        return None
    lib.hk_threads.argtypes = [ctypes.c_int]
    lib.hk_attention.argtypes = [ctypes.POINTER(AttArgs)]
    lib.hk_rescore.argtypes = [P, P, P, ctypes.c_int, ctypes.c_int, P, P, P]
    lib.hk_threads.restype = lib.hk_attention.restype = lib.hk_rescore.restype = None
    lib.hk_threads(threads)
    return lib


def check():
    import math
    import time

    import torch

    from plamo3_hybrid import LO, rms, rot

    lib = load(3)
    assert lib is not None
    rng = np.random.default_rng(0)
    nh, nkv, hd, ctx, C, R = 24, 4, 128, 256, 4, 128
    g, qd, kd = nh // nkv, nh * hd, nkv * hd
    N = qd + 2 * kd
    T = torch.from_numpy
    scale = rng.uniform(0.01, 0.03, N).astype(np.float32)
    nq, nk = (rng.uniform(0.5, 3, hd).astype(np.float32) for _ in "ab")
    ang = np.outer(np.arange(ctx), 1e4 ** (-np.arange(hd // 2) / (hd // 2)))
    cos, sin = (np.concatenate([f(ang)] * 2, -1).astype(np.float32) for f in (np.cos, np.sin))
    K, V = (np.zeros((40, nkv, ctx, hd), np.float16) for _ in "ab")
    # prompts of several lengths, then a pass of single tokens and one more chunk: the shapes serving makes
    lens = [1, 7, 30, 64]
    passes = [[(s, n, 0) for s, n in enumerate(lens)],
              [(s, 1, n) for s, n in enumerate(lens)] + [(9, 40, 0)], [(3, 5, 65), (0, 1, 2)]]
    for segs in passes:
        slot = np.concatenate([[s] * n for s, n, _ in segs]).astype(np.int32)
        pos = np.concatenate([np.arange(a, a + n) for _, n, a in segs]).astype(np.int32)
        n = len(slot)
        qkv = rng.normal(0, 40, (C, R, N // C)).astype(np.float16)
        out = np.full((2 * R, qd), 99, np.int8)
        ptr = lambda x: x.ctypes.data
        a = AttArgs(*map(ptr, (qkv, scale, nq, nk, cos, sin, K, V, slot, pos, out)), n, R, C, nh, nkv, hd, ctx, LO)
        lib.hk_attention(ctypes.byref(a))
        x = T(qkv[:, :n].astype(np.float32)).permute(1, 0, 2).reshape(n, N) * T(scale)
        cs, sn = T(cos)[pos][:, None], T(sin)[pos][:, None]
        q, k = rms(x[:, :qd].reshape(n, nh, hd), T(nq)), rms(x[:, qd:qd + kd].reshape(n, nkv, hd), T(nk))
        q, k, v = q * cs + rot(q) * sn, k * cs + rot(k) * sn, x[:, qd + kd:].reshape(n, nkv, hd)
        for have, want in ((K, k), (V, v)):  # the cache: within a fp16 step (they round k separately)
            have, want = have[slot, :, pos].astype(np.float32), want.numpy()
            assert (np.abs(have - want) <= 1.01 * np.spacing(np.abs(want).astype(np.float16)).astype(np.float32)).all()
        Kt, Vt = T(K.astype(np.float32)), T(V.astype(np.float32))
        att = torch.empty(n, qd)
        for r in range(n):
            S = pos[r] + 1
            sc = q[r].reshape(nkv, g, hd) @ Kt[slot[r], :, :S].transpose(-1, -2) / math.sqrt(hd)
            att[r] = (torch.softmax(sc, -1) @ Vt[slot[r], :, :S]).reshape(qd)
        y = att / (att.abs().amax(-1, keepdim=True).clamp_min(1e-8) / 127.0)
        got = out[0:2 * n:2].astype(np.float64) + out[1:2 * n:2] / LO
        err = np.abs(got - y.numpy()).max()
        assert err < 0.004, err  # a step of the lo part is 1 / 254
        assert not out[2 * n:].any()
        print(f"attention, {n} rows: max error {err:.4f} of 127")
    W = rng.integers(-127, 128, (5000, 2560), dtype=np.int8)
    s, x = rng.uniform(0.1, 1, 5000).astype(np.float32), rng.normal(0, 1, (9, 2560)).astype(np.float32)
    at = np.arange(10, dtype=np.int64) * 42
    cols = rng.integers(0, 5000, at[-1])
    ids = np.zeros(9, np.int64)
    lib.hk_rescore(ptr(W), ptr(s), ptr(x), 9, 2560, ptr(cols), ptr(at), ptr(ids))
    want = [cols[a:a + 42][int(np.argmax(W[cols[a:a + 42]].astype(np.float32) @ x[r] * s[cols[a:a + 42]]))]
            for r, a in enumerate(at[:-1])]
    assert ids.tolist() == [int(w) for w in want]
    print("rescore ok")
    # speed: 128 one-token rows at position 100
    slot, pos = (np.arange(128) % 40).astype(np.int32), np.full(128, 100, np.int32)
    a.slot, a.pos, a.n = ptr(slot), ptr(pos), 128
    t = time.perf_counter()
    for _ in range(24):
        lib.hk_attention(ctypes.byref(a))
    print(f"24 layers, 128 rows at position 100: {1e3 * (time.perf_counter() - t):.1f} ms")


if __name__ == "__main__":
    check()
