"""MLX on the workloads of bench_stock.mm: python bench_mlx.py DIR, the folder that bench_stock wrote its inputs and results to."""
import statistics
import sys
import time
from pathlib import Path

import mlx.core as mx
import numpy as np

ROOT = Path(sys.argv[1])


def attention(k, q, v):
    return mx.softmax(q @ k.swapaxes(1, 2) * 0.125, axis=-1) @ v


def fast_attention(k, q, v):
    return mx.fast.scaled_dot_product_attention(q[None], k[None], v[None], scale=0.125)[0]


def product(a, b):
    return a @ b


def matmul(m, k, n):
    return f"matmul {m}x{k}x{n}", {"a": (m, k), "b": (k, n)}, {"": product}


HEADS = (12, 1024, 64)
WORKS = [matmul(*z) for z in [(512, 512, 512), (1024, 1024, 1024), (2048, 2048, 2048), (4096, 4096, 4096), (1, 4096, 4096), (32, 2048, 4096)]] + [
    ("matmul 256 of 64x64x64", {"a": (256, 64, 64), "b": (256, 64, 64)}, {"": product}),
    ("attention 12x1024x64", {"k": HEADS, "q": HEADS, "v": HEADS}, {"": attention, ", fast": fast_attention}),
    ("softmax 4096x1024", {"x": (4096, 1024)}, {"": lambda x: mx.softmax(x, axis=1)}),
    ("elementwise 2048x2048", {"x": (2048, 2048), "y": (2048, 2048)}, {"": lambda x, y: (x * y + mx.tanh(x)) / (y * y + 1)}),
    ("sum of rows 4096x4096", {"x": (4096, 4096)}, {"": lambda x: x.sum(axis=1)}),
]


def main():
    print("MLX", mx.__version__)
    for name, inputs, ways in WORKS:
        base = ROOT / name.replace(" ", "_")
        if not Path(f"{base}.out.f32").exists():
            continue
        want = np.fromfile(f"{base}.out.f32", np.float32)
        for bits, dtype in ((32, mx.float32), (16, mx.float16)):
            args = [mx.array(np.fromfile(f"{base}.{n}.f32", np.float32).reshape(s)).astype(dtype) for n, s in inputs.items()]
            mx.eval(args)
            for way, f in ways.items():
                g = mx.compile(f)
                times = []
                for k in range(50):
                    t = time.perf_counter()
                    y = g(*args)
                    mx.eval(y)
                    if k >= 10:
                        times.append((time.perf_counter() - t) * 1e3)
                got = np.array(y.astype(mx.float32)).ravel()
                off = np.abs(got - want).max() / np.abs(want).max()
                print(f"{name:<24} {f'MLX fp{bits}{way}':<28} {statistics.median(times):8.3f} ms   difference {off:.1e}", flush=True)


main()
