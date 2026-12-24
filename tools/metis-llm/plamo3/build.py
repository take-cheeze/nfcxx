"""Quantize (SmoothQuant PTQ) and compile PLaMo 3 Translate 2B for the Metis card.

Runs on a host with enough RAM (the 2.85B-parameter fp32 model needs ~11 GB); the
compiled directory is then copied to the machine with the card.

    python build.py CHECKPOINT CALIB.jsonl OUT_DIR [--seq-len 512] [--num-cal 256]

CALIB.jsonl rows are {"ids": [...], ...}: token ids in PLaMo's translate-prompt format.
"""

import argparse
import json
import os
import random
import sys
import time
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import zipfile  # noqa: E402

import torch  # noqa: E402

import plamo3_ax  # noqa: E402
from axelera.transformers import HardwareGeneration  # noqa: E402


def calibration_batches(path, n, seq_len, seed=0):
    rows = [json.loads(line)["ids"] for line in open(path)]
    random.Random(seed).shuffle(rows)
    out = []
    for ids in rows[:n]:
        ids = torch.tensor([ids[:seq_len]])
        out.append({"input_ids": ids, "attention_mask": torch.ones_like(ids)})
    return out


def slim_axm(path):
    """Drop the float32 weight files model.json does not reference (the matrices before int8 folding, ~80% of the
    archive). Members are rewritten whole: the runtime's loader rejects entries written with data descriptors."""
    tmp = path.with_suffix(".axm.tmp")
    with zipfile.ZipFile(path) as z, zipfile.ZipFile(tmp, "w", zipfile.ZIP_STORED) as o:
        program = z.read("model.json").decode()
        for i in z.infolist():
            name = i.filename.rsplit("/", 1)[-1]
            if "float32" in name and name not in program:
                continue
            zi = zipfile.ZipInfo(i.filename, i.date_time)
            zi.external_attr = i.external_attr
            o.writestr(zi, z.read(i))
    before = path.stat().st_size
    tmp.replace(path)
    print(f"model.axm {before / 1e9:.1f} -> {path.stat().st_size / 1e9:.1f} GB", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("checkpoint")
    ap.add_argument("calib")
    ap.add_argument("out", type=Path)
    ap.add_argument("--seq-len", type=int, default=512)
    ap.add_argument("--num-cal", type=int, default=256)
    ap.add_argument("--smooth-quant-alpha", type=float, default=0.8)
    ap.add_argument("--smooth-qk-alpha", type=float, default=0.5)
    ap.add_argument("--quantized", type=Path, help="reuse a saved quantized model, skip PTQ")
    ap.add_argument("--prefill-lens", default="", help="extra prefill graph lengths, e.g. 64,128,256")
    ap.add_argument("--num-cores", type=int, help="AI cores to compile for (the SDK's LLM path uses its default, 1)")
    ap.add_argument("--keep-float", action="store_true", help="keep the unreferenced float32 weights in model.axm")
    ap.add_argument("--device", default="cuda" if torch.cuda.is_available() else "cpu")
    a = ap.parse_args()
    dev = torch.device(a.device)

    t = time.time()
    if a.quantized:
        model = plamo3_ax.AxPlamo3ForCausalLM.load(a.quantized).to(dev)
    else:
        model = plamo3_ax.from_plamo(a.checkpoint).to(dev)
        model.export_components_to_graph_modules()
        print(f"export done in {time.time() - t:.0f}s", flush=True)
        model.optimize(
            generation=HardwareGeneration.METIS,
            calibration_dataloader=calibration_batches(a.calib, a.num_cal, a.seq_len),
            smooth_quant_alpha=a.smooth_quant_alpha,
            smooth_qk_alpha=a.smooth_qk_alpha,
            device=dev,
            progress_bar=True,
        )
        print(f"PTQ done in {time.time() - t:.0f}s", flush=True)
        model.save(a.out / "quantized_model")
    model.config.prefill_lens = [int(q) for q in a.prefill_lens.split(",") if q]
    if a.num_cores:
        import axelera.graph_compiler.config as gcc

        base = gcc.CompilerConfig
        gcc.CompilerConfig = lambda **kw: base(**kw, num_cores=a.num_cores)
    t = time.time()
    model.compile(
        output_dir=str(a.out),
        generation=HardwareGeneration.METIS,
        max_seq_len=a.seq_len,
        load_to_device=False,
    )
    print(f"compile done in {time.time() - t:.0f}s -> {a.out}", flush=True)
    if not a.keep_float:
        slim_axm(a.out / "model.axm")


if __name__ == "__main__":
    main()
