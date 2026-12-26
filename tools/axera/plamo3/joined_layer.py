"""PLaMo 3 decoder layers as template-less joined programs (program_gen.decoder_layer): calibrated on common.CALIB,
built without Pulsar2, run on the card on the last rows of a held-out prompt and compared with the float model.

    python joined_layer.py [--codes DIR] ROWS SLOTS LAYER...     # needs traj.py's files; WORK/joined/layer<L>_r<ROWS>_s<SLOTS>.axmodel

``--codes``: 4-bit weights, from DIR/<layer>.npz with the GPTQ codes ``<name>_q [out, in]`` (-8 to 7) and the scales
``<name>_s`` of qkv, o, gu (gate_up) and d (down).
"""

import argparse
import math
import os
import sys

import common as K
import numpy as np
import onnx
import program_gen as pg
import pulsar2_docker as pd

EPS = 1e-6
PROMPT = "tokyo"


def weights(m, layer: int, codes: str | None = None) -> dict:
    w = lambda name: m.w(f"model.layers.layers.{layer}.{name}.weight").astype(np.float32)
    matrices = {"qkv": "mixer.qkv_proj", "o": "mixer.o_proj", "gate_up": "mlp.gate_up_proj", "down": "mlp.down_proj"}
    gains = {
        "g_in": (1, "pre_mixer_norm"), "g_q": (1, "mixer.q_norm"), "g_k": (1, "mixer.k_norm"),
        "g_out": (0.2, "post_mixer_norm"), "g_pre": (1, "pre_mlp_norm"), "g_post": (0.2**1.5, "post_mlp_norm"),
    }  # fmt: skip
    out = {n: a + w(t) for n, (a, t) in gains.items()}
    if codes is None:
        return out | {n: w(t).T.copy() for n, t in matrices.items()}
    z = np.load(os.path.join(codes, f"{layer:02d}.npz"))
    for n, of in zip(matrices, ("qkv", "o", "gu", "d"), strict=True):
        out[n + "_scales"] = z[of + "_s"].reshape(-1)
        out[n] = z[of + "_q"].T * out[n + "_scales"]
    return out


def inputs(m, layer: int, z, first: int, rows: int, slots: int, masked: float) -> dict:
    """Rows ``first`` on of trajectory ``z``; the positions before them are the start of the cache. ``masked``: what
    the mask subtracts from the score of a slot that is not seen."""
    full = (layer + 1) % m.pattern == 0
    at = np.outer(np.arange(first, first + rows), m.inv_full if full else m.inv_local)
    at, gain, half = np.concatenate([at, at], -1), m.conc if full else 1.0, m.hd // 2
    sin, cos = np.sin(at) * gain, np.cos(at) * gain
    mask = np.triu(np.full((rows, slots), -masked), slots - rows + 1)
    mask[:, first : slots - rows] = -masked
    x = {"x": z[f"h_in{layer}"][first : first + rows], "cos": cos, "mask": mask}
    x["rot"] = np.concatenate([-sin[:, :half], sin[:, half:]], -1)
    if slots > rows:
        for n in "kv":
            x[n] = np.zeros((m.nkv, slots - rows, m.hd))
            x[n][:, :first] = z[f"{n}{layer}"][:, :first]
    return {n: np.array(v, np.float32) for n, v in x.items()}


def calibrate(m, layer: int, w: dict, scale: float) -> tuple[dict, float]:
    """Grids over the calibration prompts, and ``masked``: enough to make a weight 0, no more, as it widens a grid."""
    samples = []
    for name in K.CALIB:
        z = np.load(K.traj_path(name))
        rows = min(len(z["ids"]) // 16 * 16, 112)
        samples.append((pg.Shape(rows, rows, m.nh, m.nkv, m.hd), z))
    given = lambda sh, z, masked: inputs(m, layer, z, 0, sh.rows, sh.rows, masked)
    spread = [
        np.ptp(pg.decoder_attention_values(sh, w, EPS, scale, given(sh, z, 0), K.C)["s"]) for sh, z in samples
    ]
    masked = float(max(spread)) + 16
    cals = [pg.calibrate_decoder_layer(sh, w, EPS, scale, given(sh, z, masked), K.C) for sh, z in samples]
    return pg.fit_sums(pg.merge_calibrations(cals)), masked


def main(argv: list[str]) -> int:
    args = argparse.ArgumentParser()
    args.add_argument("--codes")
    args.add_argument("numbers", type=int, nargs="+", metavar="ROWS SLOTS LAYER...")
    args = args.parse_args(argv[1:])
    rows, slots, *layers = args.numbers
    m, z = K.model(), np.load(K.traj_path(PROMPT))
    sh, scale = pg.Shape(rows, slots, m.nh, m.nkv, m.hd), float(np.float32(1 / math.sqrt(m.hd)))
    first, keep, bad = len(z["ids"]) - rows, K.keep_mask(), 0
    os.makedirs(os.path.join(K.WORK, "joined"), exist_ok=True)
    for layer in layers:
        w = weights(m, layer, args.codes)
        cal, masked = calibrate(m, layer, w, scale)
        path = os.path.join(K.WORK, "joined", f"layer{layer}_r{rows}_s{slots}{'_w4' if args.codes else ''}.axmodel")
        onnx.save(pg.decoder_layer_model(sh, w, EPS, scale, cal, K.C, cores=3), path)
        x = pg.decoder_layer_inputs(sh, inputs(m, layer, z, first, rows, slots, masked), cal, K.C)
        r = pd.run_on_device_with_inputs(path, {n: v.tobytes() for n, v in x.items()})
        if r.error:
            bad += 1
            print(f"layer {layer}: device error {r.error[-200:]}", flush=True)
            continue
        y = np.frombuffer(r.outputs[3], np.float32).reshape(rows, -1)[:, keep]  # c_y, k_new, v_new, y
        want = z[f"h_out{layer}"][first:][:, keep]
        norm = lambda v: np.linalg.norm(v, axis=1)
        error = 100 * norm(y - want) / norm(want)
        ms = pd.run_on_device(path, repeat=30, warmup=5)["min_ms"]
        print(f"layer {layer}: {ms} ms, error of a row {np.median(error):.2f}% (median), {error.max():.2f}% (worst)", flush=True)
    return bad


if __name__ == "__main__":
    sys.exit(main(sys.argv))
