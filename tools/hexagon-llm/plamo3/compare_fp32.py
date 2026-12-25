#!/usr/bin/env python3
"""How close a build's translations are to the float32 checkpoint's own (run_q8b.py --ids-file PROMPTS --out-ids OUT):

  compare_fp32.py ref CHECKPOINT PROMPTS.json REF.json --max-new 24      # the fp32 model's greedy translations, on the CPU
  compare_fp32.py score CHECKPOINT PROMPTS.json REF.json OUT.json ...    # each OUT against the fp32 model

score reports, for each file: the output tokens that are the fp32 model's own choice after the same preceding tokens
(teacher-forced), the texts whose tokens are all the same as REF's, and chrF of the texts against REF's (sacrebleu). It says how
far a build is from float32, not how good a translation is. Needs torch, transformers 4.57 (the checkpoint's remote code), sacrebleu.
"""
import argparse
import json
import time

import numpy as np

STOP = (1, 16)


def load(checkpoint):
    import torch
    from transformers import AutoModelForCausalLM

    return AutoModelForCausalLM.from_pretrained(checkpoint, trust_remote_code=True, dtype=torch.float32).eval()


def greedy(m, prompts, max_new, batch):
    """greedy continuations, left-padded batches of similar length, no longer than a build's (max_new tokens, a stop token kept)"""
    import torch

    order, out = sorted(range(len(prompts)), key=lambda i: len(prompts[i])), [None] * len(prompts)
    for at in range(0, len(order), batch):
        idx = order[at:at + batch]
        L = max(len(prompts[i]) for i in idx)
        ids = torch.full((len(idx), L), 3)
        att = torch.zeros_like(ids)
        for r, i in enumerate(idx):
            ids[r, L - len(prompts[i]):] = torch.tensor(prompts[i])
            att[r, L - len(prompts[i]):] = 1
        with torch.no_grad():
            g = m.generate(ids, attention_mask=att, max_new_tokens=max_new, do_sample=False, eos_token_id=list(STOP), pad_token_id=3)
        for r, i in enumerate(idx):
            x = g[r, L:].tolist()
            out[i] = x[:next((j for j, t in enumerate(x) if t in STOP), len(x) - 1) + 1]
    return out


def choices(m, prompts, outs, batch=16):
    """for each output token: whether it is m's greedy choice after the prompt and the output so far, and how far below it is"""
    import torch

    hit, gap = [None] * len(outs), []
    order = sorted(range(len(outs)), key=lambda i: len(prompts[i]) + len(outs[i]))
    for at in range(0, len(order), batch):
        idx = order[at:at + batch]
        seqs = [prompts[i] + outs[i][:-1] for i in idx]
        L = max(map(len, seqs))
        ids, att = torch.full((len(idx), L), 3), torch.zeros((len(idx), L), dtype=torch.long)
        for r, s in enumerate(seqs):  # (right-padded: a row's own tokens never see the padding)
            ids[r, :len(s)] = torch.tensor(s)
            att[r, :len(s)] = 1
        with torch.no_grad():
            h = m.model(input_ids=ids, attention_mask=att).last_hidden_state
            for r, i in enumerate(idx):
                lg = m.lm_head(h[r, len(prompts[i]) - 1:len(seqs[r])])
                t = torch.tensor(outs[i])
                hit[i] = (lg.argmax(-1) == t).numpy()
                gap.append((lg.max(-1).values - lg.gather(1, t[:, None])[:, 0]).numpy())
    return hit, np.concatenate(gap)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=["ref", "score"])
    ap.add_argument("checkpoint")
    ap.add_argument("prompts")
    ap.add_argument("ref")
    ap.add_argument("outs", nargs="*")
    ap.add_argument("--max-new", type=int, default=24)
    ap.add_argument("--batch", type=int, default=16)
    a = ap.parse_args()
    prompts = json.load(open(a.prompts))
    m = load(a.checkpoint)
    if a.cmd == "ref":
        t0 = time.time()
        out = greedy(m, prompts, a.max_new, a.batch)
        json.dump(out, open(a.ref, "w"))
        print("%d texts, %d tokens in %.0f s" % (len(out), sum(map(len, out)), time.time() - t0))
        return
    import sacrebleu
    from transformers import AutoTokenizer

    tok = AutoTokenizer.from_pretrained(a.checkpoint, trust_remote_code=True)
    text = lambda o: [tok.decode(x, skip_special_tokens=True) for x in o]  # noqa: E731
    ref = json.load(open(a.ref))
    want = text(ref)
    for path in a.outs:
        out = json.load(open(path))
        assert len(out) == len(ref), "%s: %d texts, not %d" % (path, len(out), len(ref))
        hit, gap = choices(m, prompts, out)
        n = sum(map(len, hit))
        print("%-28s fp32's own choice: %d of %d tokens (%.1f %%), the others a median %.2f below it in logits; same tokens: %d of %d texts; chrF %.1f" % (
            path.split("/")[-1], sum(h.sum() for h in hit), n, 100 * sum(h.sum() for h in hit) / n, np.median(gap[gap > 0]) if (gap > 0).any() else 0,
            sum(x == y for x, y in zip(out, ref)), len(ref), sacrebleu.corpus_chrf(text(out), [want]).score), flush=True)


if __name__ == "__main__":
    main()
