#!/usr/bin/env python3
"""RoiAlign in a SHAVE kernel of ours (roialign.c), checked against a float64 reference and timed on the NPU.

  python3 examples/roialign.py --movi-root ~/movitools/MVC_DEPEND --wine-host host --side 64 --boxes 100

The kernel's own time is the slope over repeats inside one inference, so transfers are not in it; the time of one
inference is printed too. `--host-only` checks the packed sampling table alone, without NPU or MoviTools.
"""
import argparse
import pathlib
import statistics
import sys
import time

import numpy as np

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))

MAGIC, BINS, TAPS, LANES = 0x3A7C5D21, 7, 4, 32


def axis(low, high, side):
    """Positions and weights [7, 4] of a box's bins along one axis: 2 samples a bin, 2 neighbours a sample."""
    high = max(high, low + 1)  # ONNX: a box has at least one pixel
    p = low + (np.arange(2 * BINS) + 0.5) * (high - low) / (2 * BINS)
    outside = (p < -1) | (p > side)
    p = np.clip(p, 0, side - 1)
    near = np.floor(p).astype(int)
    far = np.minimum(near + 1, side - 1)
    weight = np.stack([1 - (p - near), p - near], 1) * np.where(outside, 0, 0.5)[:, None]
    return np.stack([near, far], 1).reshape(BINS, TAPS), weight.reshape(BINS, TAPS)


def pack(image, boxes):
    """The kernel's input for a map [side, side, channels] and boxes [n, (x0, y0, x1, y1)]."""
    side = image.shape[0]
    parts = [np.array([MAGIC] + [0] * 15, np.uint32).view(np.int16), image.astype(np.float16).reshape(-1).view(np.int16)]
    for x0, y0, x1, y1 in boxes.astype(float):
        for low, high in ((y0, y1), (x0, x1)):
            index, weight = axis(low, high, side)
            parts += [index.astype(np.int16).reshape(-1), weight.astype(np.float16).reshape(-1).view(np.int16)]
    return np.concatenate(parts).view(np.float16)


def unpack_and_run(packed, side, boxes, channels):
    """What the kernel computes, from its packed input, in float64."""
    at = LANES + side * side * channels
    image = packed[LANES:at].reshape(side, side, channels).astype(float)
    table = packed[at:at + boxes * 16 * BINS].view(np.int16).reshape(boxes, 4, BINS, TAPS)
    weight = table.view(np.float16).astype(float)
    out = np.empty((boxes, BINS, BINS, channels))
    for b in range(boxes):
        taps = image[table[b, 0][:, None, :, None], table[b, 2][None, :, None, :]]
        out[b] = np.einsum("yj,xi,yxjic->yxc", weight[b, 1], weight[b, 3], taps)
    return out


def reference(image, boxes):
    """RoiAlign as ONNX defines it (average, output_half_pixel, sampling_ratio 2), one sample at a time."""
    side = image.shape[0]
    out = np.zeros((len(boxes), BINS, BINS, image.shape[2]))
    for b, (x0, y0, x1, y1) in enumerate(boxes.astype(float)):
        x1, y1 = max(x1, x0 + 1), max(y1, y0 + 1)  # at least one pixel
        for i in range(2 * BINS):
            y = y0 + (i + 0.5) * (y1 - y0) / (2 * BINS)
            for j in range(2 * BINS):
                x = x0 + (j + 0.5) * (x1 - x0) / (2 * BINS)
                if not (-1 <= y <= side and -1 <= x <= side):
                    continue
                cy, cx = min(max(y, 0), side - 1), min(max(x, 0), side - 1)
                r, c = int(cy), int(cx)
                r1, c1, fy, fx = min(r + 1, side - 1), min(c + 1, side - 1), cy - r, cx - c
                out[b, i // 2, j // 2] += 0.25 * ((1 - fy) * ((1 - fx) * image[r, c] + fx * image[r, c1])
                                                  + fy * ((1 - fx) * image[r1, c] + fx * image[r1, c1]))
    return out


def relative_error(got, want):
    return float(np.sqrt(np.square(got - want).mean() / np.square(want).mean()))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--movi-root", type=pathlib.Path)
    p.add_argument("--wine-host", type=pathlib.Path, help="directory holding npubuild.exe")
    p.add_argument("--side", type=int, default=64)
    p.add_argument("--boxes", type=int, default=100)
    p.add_argument("--vectors", type=int, default=1, help="channels / 32")
    p.add_argument("--bench", type=int, default=40)
    p.add_argument("--host-only", action="store_true")
    p.add_argument("--work", type=pathlib.Path, default=pathlib.Path("roialign-run"))
    a = p.parse_args()

    channels = LANES * a.vectors
    r = np.random.default_rng(0)
    image = r.normal(size=(a.side, a.side, channels)).astype(np.float16).astype(float)
    corner = r.uniform(-3, a.side * 0.75, (a.boxes, 2))  # some boxes leave the map
    boxes = np.concatenate([corner, corner + r.uniform(0, a.side * 0.3, (a.boxes, 2))], 1)
    packed = pack(image, boxes)
    want = reference(image, boxes)
    error = relative_error(unpack_and_run(packed, a.side, a.boxes, channels), want)
    print(f"packed table: error {error:.5f}")
    if error > 2e-3:
        raise SystemExit("FAIL")
    if a.host_only:
        return
    if not (a.movi_root and a.wine_host):
        p.error("--movi-root and --wine-host are needed to run on the NPU")

    import openvino as ov
    import run_kernel as rk

    elements = (max(packed.size, want.size) + 1023) // 1024 * 1024
    if elements > 200704:
        raise SystemExit(f"{elements} fp16 elements do not fit one tile's memory (at most 200704)")
    feed = np.zeros(elements, np.float16)
    feed[:packed.size] = packed
    work = a.work.resolve()
    work.mkdir(parents=True, exist_ok=True)
    wine = rk.Wine(a.movi_root, a.wine_host)
    base = rk.base_blob(elements, work).read_bytes()
    at, size = rk.section(base, "shave.text")
    core = ov.Core()
    for shaves in (1, 2):
        ms = {}
        for repeat in (1, 9):
            defines = dict(SIDE=a.side, BOXES=a.boxes, V=a.vectors, HALF=elements, SHAVES=shaves, REPEAT=repeat)
            source = work / "kernel.c"
            source.write_text("".join(f"#define {k} {v}\n" for k, v in defines.items()) + (HERE / "roialign.c").read_text())
            text, _ = rk.build_text(source, "nr_probe_kernel", work, wine, a.movi_root)
            if len(text) > size:
                raise SystemExit(f"kernel text {len(text)} bytes exceeds shave.text {size}")
            patched = bytearray(base)
            patched[at:at + size] = text + bytes(size - len(text))
            request = core.import_model(bytes(patched), "NPU").create_infer_request()
            got = np.array(next(iter(request.infer({0: feed}).values())))[:want.size].reshape(want.shape).astype(float)
            error = relative_error(got, want)
            if not error < 2e-3:
                raise SystemExit(f"FAIL: {shaves} SHAVE, repeat {repeat}: error {error}")
            times = []
            for _ in range(a.bench):
                t = time.perf_counter()
                request.infer({0: feed})
                times.append(1e3 * (time.perf_counter() - t))
            ms[repeat] = statistics.median(times)
        print(f"PASS {shaves} SHAVE: {a.boxes} boxes, {channels} channels, map {a.side}: error {error:.5f}, "
              f"kernel {(ms[9] - ms[1]) / 8:.3f} ms, one inference {ms[1]:.2f} ms", flush=True)


if __name__ == "__main__":
    main()
