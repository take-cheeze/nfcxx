"""Float trajectories (each layer's input and output rows, its K and V) of the calibration and held-out prompts:
WORK/traj_<name>.npz. The layer builds calibrate on them; run_card.py reads the held-out prompt ids."""

import os
import sys

import numpy as np

import common as K

names = sys.argv[1:] or [*K.CALIB, *K.HELD_OUT]
os.makedirs(K.WORK, exist_ok=True)
tok, m = K.tokenizer(), K.model()
for name in names:
    ids = K.prompt_ids(tok, name)
    h = m.w("model.embed_tokens.weight")[np.asarray(ids)].astype(np.float32)
    d = {"ids": np.asarray(ids)}
    for i in range(m.L):
        d[f"h_in{i}"] = h.copy()
        cap = {}
        h = m.layer(i, h, capture=cap)
        d[f"h_out{i}"] = h.copy()
        d[f"k{i}"], d[f"v{i}"] = cap["k"], cap["v"]
    np.savez(K.traj_path(name), **d)
    print(name, len(ids), flush=True)
