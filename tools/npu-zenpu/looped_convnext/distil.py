"""Distils a Looped ConvNeXt V2 checkpoint into a copy whose blocks have constant norms, for the Intel NPU (README.md).

    python distil.py CHECKPOINT DATA OUT.npz [--grn 1234] [--ln 1234] [--minutes 40] [--batch 32] [--remat 0]

In the stages of --grn, GRN's response Nx becomes a constant for each block, pass and channel; in those of --ln, so does
LayerNorm's 1 / sigma. The copy learns the constants and all weights from the original's logits; labels are not used. DATA is
as for run.py: a folder of images a class, not the ones accuracy is measured on. Every minute the state goes to OUT.ckpt, from
which a run that was stopped goes on. Needs torch with CUDA: 5 GB for LC-11.9 at 32 images, or for LC-U4 at 24 with --remat 2.
OUT.npz is for `run.py build --distilled`.
"""
import argparse
import io
import math
import os
import queue
import threading
import time
from concurrent.futures import ThreadPoolExecutor

import numpy as np
import torch
import torch.nn.functional as F
from torch.utils.checkpoint import checkpoint

import export
import run

HALF = torch.bfloat16  # the linear layers; the norms and the depthwise convolutions stay in float32


def layernorm(x, a, b, scale=None):
    x = x - x.mean(-1, keepdim=True)
    return x * ((x.square().mean(-1, keepdim=True) + export.EPS).rsqrt() if scale is None else scale) * a + b


def conv(x, w, name, **attrs):
    return F.conv2d(x.permute(0, 3, 1, 2), w[name + ".weight"], w[name + ".bias"], **attrs).permute(0, 2, 3, 1)


def block(x, w, frozen, scales, p, key, seen):
    y = conv(x, w, p + "dwconv", padding=3, groups=x.shape[3])
    if seen is not None:
        c = y - y.mean(-1, keepdim=True)
        seen["s", key] = (c.square().mean(-1) + export.EPS).rsqrt().mean().expand(x.shape[3])
    y = layernorm(y, w[p + "norm.weight"], w[p + "norm.bias"], scales.get(key))
    y = F.gelu(F.linear(y.to(HALF), w[p + "pwconv1.weight"].to(HALF), w[p + "pwconv1.bias"].to(HALF)))
    if key in frozen:
        nx = frozen[key]
    else:
        g = (y.float().square().sum((1, 2), keepdim=True) + 1e-12).sqrt()
        nx = g / (g.mean(-1, keepdim=True) + export.EPS)
        if seen is not None:
            seen["n", key] = nx.flatten(1).mean(0)
    y = y * (1 + w[p + "grn.gamma"].view(-1) * nx).to(HALF) + w[p + "grn.beta"].view(-1).to(HALF)
    return x + F.linear(y, w[p + "pwconv2.weight"].to(HALF)).float() + w[p + "pwconv2.bias"]


def forward(x, depths, repeats, w, frozen={}, scales={}, seen=None, remat=0):
    """Logits of [N, 3, H, W]. seen: a dict that gets the images' mean ("n", key): Nx and ("s", key): 1 / sigma. The blocks of
    the first `remat` stages are computed again for the gradient instead of kept."""
    x = layernorm(conv(x.permute(0, 2, 3, 1), w, "stem.0", stride=4), w["stem.1.weight"], w["stem.1.bias"])
    for s, (d, r) in enumerate(zip(depths, repeats)):
        if not d * r:
            continue
        if s:
            p = "features.%d." % (2 * s - 1)
            x = conv(layernorm(x, w[p + "0.weight"], w[p + "0.bias"]), w, p + "1", stride=2)
        for turn in range(r):
            for i in range(d):
                p = "features.%d.stage.%d." % (2 * s, i)
                a = (x, w, frozen, scales, p, "%sgrn@%d" % (p, turn), seen)
                x = checkpoint(block, *a, use_reentrant=False) if s < remat and torch.is_grad_enabled() else block(*a)
    return F.linear(layernorm(x.mean((1, 2)), w["head_norm.weight"], w["head_norm.bias"]), w["head.weight"], w["head.bias"])


def stage(key):
    return int(key.split(".")[1]) // 2 + 1


class Images:
    """The images at 256 x 256 as JPEG in memory; batches of random crops, flips and mixtures from a thread."""

    def __init__(self, files, batch, rng):
        from PIL import Image
        self.Image, self.rng, self.pool = Image, rng, ThreadPoolExecutor(6)
        self.data = list(self.pool.map(self.shrink, files))
        self.queue = queue.Queue(4)
        self.batch = batch

    def shrink(self, path):
        im = self.Image.open(path).convert("RGB")
        w, h = im.size
        s = 256 / min(w, h)
        im = im.resize((max(256, round(w * s)), max(256, round(h * s))), self.Image.BICUBIC)
        x, y, out = (im.size[0] - 256) // 2, (im.size[1] - 256) // 2, io.BytesIO()
        im.crop((x, y, x + 256, y + 256)).save(out, "JPEG", quality=93)
        return out.getvalue()

    def crop(self, i, size=224, x=16, y=16, flip=False):
        im = self.Image.open(io.BytesIO(self.data[i])).crop((x, y, x + size, y + size))
        a = np.asarray(im.resize((224, 224), self.Image.BILINEAR), np.float32) / 255
        return (a[:, ::-1] if flip else a).transpose(2, 0, 1)

    def fixed(self, which):
        return normalize(np.stack([self.crop(i) for i in which]))

    def feed(self, which):
        def work():
            order, rng = [], self.rng
            while True:
                if len(order) < self.batch:
                    order = list(rng.permutation(which))
                jobs = []
                for _ in range(self.batch):
                    c = int(256 * math.sqrt(rng.uniform(0.4, 1)))
                    x, y = (int(v) for v in rng.integers(0, 257 - c, 2))
                    jobs.append((order.pop(), c, x, y, rng.random() < 0.5))
                a = np.stack(list(self.pool.map(lambda j: self.crop(*j), jobs)))
                if rng.random() < 0.5:
                    t = np.float32(rng.beta(0.8, 0.8))
                    a = a * t + a[::-1] * (1 - t)
                self.queue.put(a)
        threading.Thread(target=work, daemon=True).start()


def normalize(a):
    mean, std = (torch.tensor(v, device="cuda").view(1, 3, 1, 1) for v in ([0.485, 0.456, 0.406], [0.229, 0.224, 0.225]))
    return (torch.from_numpy(np.ascontiguousarray(a)).cuda() - mean) / std


def divergence(student, teacher, t=1.0):
    return F.kl_div((student / t).log_softmax(1), (teacher / t).log_softmax(1), log_target=True, reduction="batchmean") * t * t


def distil(a):
    torch.manual_seed(0)
    depths, repeats, w = export.load(a.checkpoint)
    w = {k: torch.tensor(np.array(v), device="cuda") for k, v in w.items()}
    data = Images([f for f, _ in run.images(a.data, 1 << 30)], a.batch, np.random.default_rng(0))
    order = [int(i) for i in np.random.default_rng(1).permutation(len(data.data))]
    n = min(1000, len(order) // 10)
    held, train = [order[:n][i:i + 25] for i in range(0, n, 25)], order[n:]
    with torch.no_grad():
        sums = {}
        for i in range(0, 300, 25):
            seen = {}
            forward(data.fixed(train[i:i + 25]), depths, repeats, w, seen=seen)
            for k, v in seen.items():
                sums.setdefault(k, []).append(v)
        teacher = torch.cat([forward(data.fixed(b), depths, repeats, w) for b in held])
    start = {k: torch.stack(v).mean(0) for k, v in sums.items()}
    parts = {"w": {k: v.clone() for k, v in w.items()},
             "n": {k: v for (c, k), v in start.items() if c == "n" and str(stage(k)) in a.grn},
             "s": {k: v for (c, k), v in start.items() if c == "s" and str(stage(k)) in a.ln}}
    leaves = [v.requires_grad_() for part in parts.values() for v in part.values()]
    rates = {"w": a.rate, "n": 10 * a.rate, "s": 3 * a.rate}
    opt = torch.optim.AdamW([dict(params=list(v.values()), lr=rates[c], weight_decay=0.01 * (c == "w"))
                             for c, v in parts.items() if v], betas=(0.9, 0.99))
    base = [g["lr"] for g in opt.param_groups]
    mean = [v.detach().clone() for v in leaves]  # a running mean of the weights: the result

    def check(values):
        it = iter(values)
        w, frozen, scales = ({k: next(it) for k in part} for part in parts.values())
        with torch.no_grad():
            out = torch.cat([forward(data.fixed(b), depths, repeats, w, frozen, scales) for b in held])
        return divergence(out, teacher).item(), 100 * (out.argmax(1) == teacher.argmax(1)).float().mean().item()

    step, spent, saved, state = 0, 0.0, time.time(), os.path.splitext(a.out)[0] + ".ckpt"
    if os.path.exists(state):
        c = torch.load(state, map_location="cuda")
        step, spent = c["step"], c["spent"]
        opt.load_state_dict(c["opt"])
        with torch.no_grad():
            for v, u in zip(leaves + mean, c["leaves"] + c["mean"]):
                v.copy_(u)
        print("goes on at step %d" % step, flush=True)
    print("%d images; KL %.4f, the original's class on %.1f %%" % ((len(train),) + check(leaves)), flush=True)
    data.feed(train)
    last = time.time()
    while spent < 60 * a.minutes:
        x = normalize(data.queue.get())
        for g, b in zip(opt.param_groups, base):
            g["lr"] = b * min(1, (step + 1) / 100) * (0.5 + 0.5 * math.cos(math.pi * spent / 60 / a.minutes))
        with torch.no_grad():
            t = forward(x, depths, repeats, w)
        loss = divergence(forward(x, depths, repeats, *parts.values(), remat=a.remat), t, 2.0)
        opt.zero_grad()
        loss.backward()
        torch.nn.utils.clip_grad_norm_(leaves, 1.0)
        opt.step()
        step += 1
        with torch.no_grad():
            f = min(0.998, step / (step + 10))
            for m, v in zip(mean, leaves):
                m.mul_(f).add_(v, alpha=1 - f)
        if step % 500 == 0:
            print("step %d, %.0f min: KL %.4f, %.1f %%" % ((step, spent / 60) + check(mean)), flush=True)
        now = time.time()
        spent, last = spent + now - last, now
        if now - saved > 60:
            saved = now
            torch.save(dict(step=step, spent=spent, opt=opt.state_dict(), leaves=[v.detach() for v in leaves], mean=mean),
                       state + ".tmp")
            os.replace(state + ".tmp", state)
    print("%d steps: KL %.4f, %.1f %%" % ((step,) + check(mean)), flush=True)
    it = iter(mean)
    np.savez(a.out, **{c + ":" + k: next(it).cpu().numpy() for c, part in parts.items() for k in part})
    if os.path.exists(state):
        os.remove(state)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("checkpoint")
    ap.add_argument("data")
    ap.add_argument("out")
    ap.add_argument("--grn", default="1234", help="stages with a constant GRN response")
    ap.add_argument("--ln", default="1234", help="stages with a constant LayerNorm scale")
    ap.add_argument("--minutes", type=float, default=40)
    ap.add_argument("--batch", type=int, default=32)
    ap.add_argument("--rate", type=float, default=2e-4)
    ap.add_argument("--remat", type=int, default=0, help="stages whose blocks are recomputed for the gradient")
    distil(ap.parse_args())


if __name__ == "__main__":
    main()
