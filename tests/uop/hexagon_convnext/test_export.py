"""tools/hexagon-vision/looped_convnext/export.py's layouts: the depthwise convolution as matrix products, and the tiles."""
import os
import sys

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../../tools/hexagon-vision/looped_convnext"))
import export  # noqa: E402


def untile(t):
    """[..., 1024] -> [..., 32, 32]"""
    n = t.shape[:-1]
    return t.reshape(*n, 16, 32, 2).swapaxes(-1, -2).reshape(*n, 32, 32)


rng = np.random.default_rng(0)
a = rng.integers(-99, 99, (64, 96)).astype(np.float32)
t = untile(export.tiles(a))
assert t.shape == (3, 2, 32, 32) and (t.transpose(1, 2, 0, 3).reshape(64, 96) == a).all()
assert export.tiles(a[:48, :90]).shape == (3, 2, 1024)

C, H, W = 32, 9, 16
k, b = rng.integers(-9, 9, (C, 7, 7)).astype(np.float32), rng.integers(-9, 9, C).astype(np.float32)
x = rng.integers(-9, 9, (C, H, W)).astype(np.float32)
q = np.pad(x, ((0, 0), (3, 3), (3, 3)))
want = b[:, None, None] + sum(q[:, i:i + H, j:j + W] * k[:, i, j, None, None] for i in range(7) for j in range(7))
m, bias = export.depthwise_tiles(k, b)
m = untile(m)
z = np.pad(x, ((0, 0), (3, 3), (4, 4)))  # whole blocks of 4 pixels around
for g in range(C // 8):
    blocks = z[8 * g:8 * g + 8].reshape(8, H + 6, W // 4 + 2, 4).transpose(1, 2, 0, 3).reshape(H + 6, W // 4 + 2, 32)
    got = sum(blocks[i:i + H, j:j + W // 4] @ m[g, 3 * i + j] for i in range(7) for j in range(3)) + bias[g, :32, 1]
    assert (got.reshape(H, W // 4, 8, 4).transpose(2, 0, 1, 3).reshape(8, H, W) == want[8 * g:8 * g + 8]).all()
assert (bias[:, :, 0] == 0).all() and (bias[:, 32:] == 0).all()

k, b = rng.standard_normal((96, 3, 4, 4)).astype(np.float32), rng.standard_normal(96).astype(np.float32)
x = rng.integers(0, 256, (3, 4, 4))
want = np.einsum("ncyx,cyx->n", k, (x / 255 - export.MEAN[:, None, None]) / export.STD[:, None, None]) + b
m, c = export.pixel_stem(k, b)
assert abs(m @ x.reshape(-1) + c - want).max() < 1e-4
print("test_export: ok")
