"""Greedy PLaMo 3 translation on the Metis card from a build.py output directory.

    python run_metis.py CHECKPOINT BUILD_DIR --text "..." [--target English] [--max-new 64]

CHECKPOINT only supplies the tokenizer (tokenization_plamo.py, tokenizer.jsonl); the
weights come from BUILD_DIR. Prints the ids, the text and prefill / per-token timings.
"""

import argparse
import json
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import torch  # noqa: E402

from plamo3_ax import AxPlamo3ForCausalLM  # noqa: E402

STOP = (1, 16)  # <|plamo:bos|>, <|plamo:tag|>


def prompt(text, target):
    return ("<|plamo:tag|>dataset<|plamo:msg|>translation<|plamo:tag|>input<|plamo:msg|>%s"
            "<|plamo:tag|>output<|plamo:key|>lang<|plamo:val|>%s<|plamo:msg|>" % (text, target))


def tokenizer_call(checkpoint, what, payload):
    code = ("import importlib.util, json, os, sys\n"
            "c = sys.argv[1]\n"
            "spec = importlib.util.spec_from_file_location('tp', os.path.join(c, 'tokenization_plamo.py'))\n"
            "tp = importlib.util.module_from_spec(spec); spec.loader.exec_module(tp)\n"
            "t = tp.Plamo3Tokenizer(vocab_file=os.path.join(c, 'tokenizer.jsonl'))\n"
            "p = json.loads(sys.stdin.read())\n"
            "print(json.dumps(t(p, add_special_tokens=True)['input_ids'] if sys.argv[2] == 'encode' else "
            "t.decode(p, skip_special_tokens=True)))\n")
    python = os.environ.get("TOKENIZER_PYTHON", sys.executable)
    r = subprocess.run([python, "-c", code, checkpoint, what], input=json.dumps(payload), capture_output=True,
                       text=True, check=True)
    return json.loads(r.stdout.strip().splitlines()[-1])


def evaluate(model, path, gen):
    """Greedy output against make_eval.py's float references: rows identical, and the share of reference tokens
    produced before the first difference."""
    same = agree = total = 0
    rows = [json.loads(line) for line in open(path)]
    t = time.time()
    ntok = 0
    for r in rows:
        ids, ref = r["ids"], r["ref"]
        x = dict(input_ids=torch.tensor([ids]), attention_mask=torch.ones(1, len(ids), dtype=torch.long))
        out = model.generate(**x, max_new_tokens=len(ref), **gen)[0, len(ids):].tolist()
        ntok += len(out)
        k = next((i for i, (u, v) in enumerate(zip(out, ref)) if u != v), min(len(out), len(ref)))
        same += out == ref
        agree += k
        total += len(ref)
    print(f"{same}/{len(rows)} rows identical, {agree}/{total} reference tokens before the first difference; "
          f"{ntok} tokens in {time.time() - t:.1f}s", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("checkpoint")
    ap.add_argument("build_dir")
    ap.add_argument("--text", default="今日はとても良い天気なので、公園を散歩しました。")
    ap.add_argument("--target", default="English")
    ap.add_argument("--ids", help="JSON list of prompt ids instead of --text")
    ap.add_argument("--max-new", type=int, default=64)
    ap.add_argument("--device-id", type=int, default=0)
    ap.add_argument("--fp32-head", action="store_true", help="keep the host LM head in fp32 (default: int8 dynamic)")
    ap.add_argument("--eval", help="make_eval.py output: translate its prompts, compare with the float references")
    a = ap.parse_args()

    t = time.time()
    model = AxPlamo3ForCausalLM.load_compiled(a.build_dir, device_id=a.device_id)
    if not a.fp32_head:
        model.quantize_lm_head()
    print(f"load {time.time() - t:.1f}s", flush=True)
    gen = dict(do_sample=False, use_cache=True, eos_token_id=list(STOP), pad_token_id=STOP[0])
    if a.eval:
        return evaluate(model, a.eval, gen)

    ids = json.loads(a.ids) if a.ids else tokenizer_call(a.checkpoint, "encode", prompt(a.text, a.target))
    print("prompt tokens:", len(ids), flush=True)
    x = dict(input_ids=torch.tensor([ids]), attention_mask=torch.ones(1, len(ids), dtype=torch.long))
    model.generate(**x, max_new_tokens=1, **gen)  # warm-up
    t = time.time()
    model.generate(**x, max_new_tokens=1, **gen)
    prefill = time.time() - t
    t = time.time()
    out = model.generate(**x, max_new_tokens=a.max_new, **gen)[0, len(ids):].tolist()
    total = time.time() - t
    n = len(out)
    print("ids:", out)
    print(f"prefill {prefill * 1e3:.0f} ms; {n} tokens in {total:.2f}s; "
          f"decode {(total - prefill) / max(n - 1, 1) * 1e3:.1f} ms/token", flush=True)
    print("text:", tokenizer_call(a.checkpoint, "decode", [i for i in out if i not in STOP]), flush=True)


if __name__ == "__main__":
    main()
