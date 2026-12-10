"""Float greedy references for checking a Metis build: prompts from CALIB.jsonl that build.py did not calibrate on,
translated by the eager float SDK model (on the CPU: the float model does not fit an 8 GB GPU).

    python make_eval.py CHECKPOINT CALIB.jsonl OUT.jsonl [--rows 24] [--max-new 64] [--start 0]

OUT rows are {"ids": prompt, "ref": greedy continuation up to and including the stop token}; run_metis.py --eval
compares the card's output with them.
"""

import argparse
import json
import os
import random
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import torch  # noqa: E402

import plamo3_ax  # noqa: E402
from run_metis import STOP  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("checkpoint")
    ap.add_argument("calib")
    ap.add_argument("out")
    ap.add_argument("--rows", type=int, default=24)
    ap.add_argument("--start", type=int, default=0, help="skip this many eval rows (to extend an earlier OUT)")
    ap.add_argument("--max-new", type=int, default=64)
    ap.add_argument("--skip", type=int, default=256, help="rows build.py may have calibrated on (its shuffle, seed 0)")
    a = ap.parse_args()

    rows = [json.loads(line) for line in open(a.calib)]
    order = list(range(len(rows)))
    random.Random(0).shuffle(order)  # build.py's calibration order
    pool = order[a.skip:]
    random.Random(1).shuffle(pool)
    model = plamo3_ax.from_plamo(a.checkpoint).eval()
    with open(a.out, "w") as f, torch.no_grad():
        for n, i in enumerate(pool[a.start:a.start + a.rows], a.start):
            ids = rows[i]["ids"][: rows[i]["p"]]
            t = time.time()
            out = model.generate(torch.tensor([ids]), attention_mask=torch.ones(1, len(ids), dtype=torch.long),
                                 max_new_tokens=a.max_new, do_sample=False, use_cache=True,
                                 eos_token_id=list(STOP), pad_token_id=STOP[0])[0, len(ids):].tolist()
            f.write(json.dumps({"ids": ids, "ref": out}) + "\n")
            f.flush()
            print(f"{n}: {len(ids)} + {len(out)} tokens, {time.time() - t:.0f}s", flush=True)


if __name__ == "__main__":
    main()
