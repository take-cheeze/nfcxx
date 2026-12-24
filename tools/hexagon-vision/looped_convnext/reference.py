"""Looped ConvNeXt V2 in float32 numpy, for checking the Hexagon program."""
import math

import numpy as np

from export import EPS

ERF = np.vectorize(math.erf, otypes=[np.float32])
GRID = np.linspace(-6, 6, 120001, dtype=np.float32)
CDF = 0.5 * (1 + ERF(GRID / math.sqrt(2)))


def gelu(x):
    return x * np.interp(x, GRID, CDF).astype(np.float32)


def norm(x, g, b):
    x = x - x.mean(-1, keepdims=True)
    return x / np.sqrt((x * x).mean(-1, keepdims=True) + EPS) * g + b


def patches(x, n):
    """[H, W, C] -> [H / n, W / n, C * n * n], ordered as the weights [N, C, n, n]"""
    h, w, c = x.shape
    return x.reshape(h // n, n, w // n, n, c).transpose(0, 2, 4, 1, 3).reshape(h // n, w // n, -1)


def forward(depths, repeats, w, image, seen=None):
    """image [3, 224, 224] -> logits; `seen` (a list) gets [H, W, C] after the stem, each block and each downsampling"""
    seen = [] if seen is None else seen
    linear = lambda x, p: x @ w[p + ".weight"].reshape(len(w[p + ".bias"]), -1).T + w[p + ".bias"]
    x = norm(linear(patches(image.transpose(1, 2, 0), 4), "stem.0"), w["stem.1.weight"], w["stem.1.bias"])
    seen.append(x)
    for s, (d, r) in enumerate(zip(depths, repeats)):
        if s:
            p = "features.%d." % (2 * s - 1)
            x = linear(patches(norm(x, w[p + "0.weight"], w[p + "0.bias"]), 2), p + "1")
            seen.append(x)
        for i in list(range(d)) * r:
            p = "features.%d.stage.%d." % (2 * s, i)
            k, h, n = w[p + "dwconv.weight"][:, 0], *x.shape[:2]
            q = np.pad(x, ((3, 3), (3, 3), (0, 0)))
            y = w[p + "dwconv.bias"] + sum(q[a:a + h, b:b + n] * k[:, a, b] for a in range(7) for b in range(7))
            y = gelu(linear(norm(y, w[p + "norm.weight"], w[p + "norm.bias"]), p + "pwconv1"))
            g = np.sqrt((y * y).sum((0, 1)))
            y = y + w[p + "grn.gamma"].reshape(-1) * y * (g / (g.mean() + EPS)) + w[p + "grn.beta"].reshape(-1)
            x = x + linear(y, p + "pwconv2")
            seen.append(x)
    return linear(norm(x.mean((0, 1)), w["head_norm.weight"], w["head_norm.bias"]), "head")
