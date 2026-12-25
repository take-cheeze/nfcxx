"""Looped ConvNeXt V2 checkpoints (arXiv 2612.37755) -> the packed fp16 weights build.rb compiles into a Hexagon program.

    python export.py CHECKPOINT OUTDIR      # OUTDIR/weights.bin, OUTDIR/meta.json

A checkpoint is a folder of https://huggingface.co/Looped-ConvNeXt/Recognition (config.json, model.safetensors). What can be
folded into a weight at build time is: a LayerNorm's gain and bias into the linear layer after it, and GRN's beta into the
second linear layer's bias (its gamma is applied at run time, see scripts/uopgen/targets/hexagon_convnext.rb).
"""
import json
import os
import struct
import sys

import numpy as np

EPS = 1e-6
MEAN, STD = np.float32([0.485, 0.456, 0.406]), np.float32([0.229, 0.224, 0.225])  # of the pixels / 255


def load(folder):
    """(stage depths, stage repeats, {name: float32 array})"""
    with open(os.path.join(folder, "config.json")) as f:
        cfg = json.load(f)["model_config"]
    if cfg.get("convnext_version") != 2 or cfg.get("midloop") or cfg.get("kernel_size") != 7:
        raise NotImplementedError("only ConvNeXt V2 stages with 7x7 kernels, looped as a whole")
    with open(os.path.join(folder, "model.safetensors"), "rb") as f:
        n = struct.unpack("<Q", f.read(8))[0]
        head, data = json.loads(f.read(n)), f.read()
    w = {}
    for k, v in head.items():
        if k != "__metadata__":
            if v["dtype"] != "F32":
                raise NotImplementedError(v["dtype"])
            a, b = v["data_offsets"]
            w[k] = np.frombuffer(data[a:b], np.float32).reshape(v["shape"])
    if 0 in cfg["stage_depths"] or 0 in cfg["stage_repeats"]:
        raise NotImplementedError("a model without all four stages")
    return cfg["stage_depths"], cfg["stage_repeats"], w


def tiles(a):
    """[K, N] -> HMX fp16 weight tiles [N / 32][K / 32][1024], padded with zeros to whole tiles"""
    k, n = a.shape
    a = np.pad(a, ((0, -k % 32), (0, -n % 32)))
    k, n = a.shape
    return a.reshape(k // 32, 16, 2, n // 32, 32).transpose(3, 0, 1, 4, 2).reshape(n // 32, k // 32, 1024).astype(np.float16)


def lanes(v):
    """[C] -> the vectors of a value per channel: channel c in halfwords 2c and 2c + 1 (a vector holds two pixels)"""
    return np.repeat(np.pad(v, (0, -len(v) % 32)), 2).astype(np.float16)


def biases(v):
    """[N] -> an HMX bias table for each 32 outputs: word i's high half is output i's fp16 bias; the second 32 words stay 0"""
    t = np.zeros((-(-len(v) // 32), 64, 2), np.float16)
    t[:, :32, 1] = np.pad(v, (0, -len(v) % 32)).reshape(-1, 32)
    return t


def depthwise_tiles(k, b):
    """[C, 7, 7] -> the weight tiles [C / 8][7 rows x 3 blocks][1024] of the depthwise convolution as matrix products, and its
    bias tables. A tile's 32 lanes are 8 channels x 4 horizontal pixels: the output pixels o of a block take the pixels i of the
    block at offset d with the taps 4 d + i - o."""
    c = len(k)
    m = np.zeros((c // 8, 21, 32, 32), np.float32)
    for d in range(-1, 2):
        for i in range(4):
            for o in range(4):
                x = 4 * d + i - o
                if abs(x) <= 3:
                    for q in range(8):
                        m[:, d + 1::3, 4 * q + i, 4 * q + o] = k[q::8, :, x + 3]
    m = m.reshape(c // 8, 21, 16, 2, 32).transpose(0, 1, 2, 4, 3).reshape(c // 8, 21, 1024).astype(np.float16)
    return m, biases(np.repeat(b, 4))


def pixel_stem(k, b):
    """the first convolution [N, 3, 4, 4] for pixels 0 .. 255 instead of normalized ones: (weights [N, 48], bias)"""
    return (k / (255 * STD)[:, None, None]).reshape(len(k), -1), b - np.einsum("ncyx,c->n", k, MEAN / STD)


def pack(depths, w):
    """{name: array} in the layouts the kernels read"""
    out = {}

    def linear(name, k, bias):  # k [N, K]
        out[name + ".w"], out[name + ".b"] = tiles(k.T), biases(bias)

    k = w["stem.0.weight"]
    linear("stem", k.reshape(len(k), -1), w["stem.0.bias"])
    linear("stem8", *pixel_stem(k, w["stem.0.bias"]))
    out["stem.gain"], out["stem.offset"] = lanes(w["stem.1.weight"]), lanes(w["stem.1.bias"])
    for s, d in enumerate(depths):
        if s:
            p = "features.%d." % (2 * s - 1)
            g, o, k = w[p + "0.weight"], w[p + "0.bias"], w[p + "1.weight"]  # k [N, C, 2, 2]
            linear("down%d" % s, (k * g[:, None, None]).transpose(0, 2, 3, 1).reshape(len(k), -1),
                   w[p + "1.bias"] + np.einsum("ncyx,c->n", k, o))
        for i in range(d):
            p, q = "features.%d.stage.%d." % (2 * s, i), "s%d.%d." % (s, i)
            k = w[p + "dwconv.weight"][:, 0]
            c = len(k)
            if s < 2:
                out[q + "dw.w"], out[q + "dw.b"] = depthwise_tiles(k, w[p + "dwconv.bias"])
            else:
                taps = np.concatenate([k.reshape(c, 49), w[p + "dwconv.bias"][:, None]], 1)  # [C, 50]
                out[q + "dw"] = np.repeat(taps.reshape(c // 32, 32, 50).transpose(0, 2, 1), 2, axis=2).astype(np.float16)
            k = w[p + "pwconv1.weight"]
            linear(q + "1", k * w[p + "norm.weight"], w[p + "pwconv1.bias"] + k @ w[p + "norm.bias"])
            k = w[p + "pwconv2.weight"]
            linear(q + "2", k, w[p + "pwconv2.bias"] + k @ w[p + "grn.beta"].reshape(-1))
            out[q + "gamma"] = w[p + "grn.gamma"].reshape(-1)
    k = w["head.weight"]
    linear("head", k * w["head_norm.weight"], w["head.bias"] + k @ w["head_norm.bias"])
    return out


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    depths, repeats, w = load(sys.argv[1])
    os.makedirs(sys.argv[2], exist_ok=True)
    meta = {"depths": depths, "repeats": repeats, "classes": len(w["head.bias"]), "at": {}}
    pos = 0
    with open(os.path.join(sys.argv[2], "weights.bin"), "wb") as f:
        for name, a in pack(depths, w).items():
            if a.dtype == np.float16 and not np.isfinite(a).all():
                sys.exit(name + ": a weight is out of fp16's range")
            f.write(b"\0" * (-pos % 128))
            pos += -pos % 128
            meta["at"][name] = pos
            f.write(np.ascontiguousarray(a).tobytes())
            pos += a.nbytes
        f.write(b"\0" * (-pos % 128))
    with open(os.path.join(sys.argv[2], "meta.json"), "w") as f:
        json.dump(meta, f)
    print("%s: %.1f MB, depths %s, passes %s" % (sys.argv[2], pos / 1e6, depths, repeats))


if __name__ == "__main__":
    main()
