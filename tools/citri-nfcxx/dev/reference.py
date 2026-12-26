"""The float32 logits of tools/hexagon-llm/common/llm_reference.py for a short chat, for compare.rb. Needs numpy and tokenizers.

usage: reference.py CHECKPOINT OUT_DIR
"""

import os
import sys

import numpy as np
from tokenizers import Tokenizer

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../hexagon-llm/common"))
from llm_reference import Model  # noqa: E402

CHAT = (
    "<|im_start|>user\nWhat is the capital of France? Answer in one sentence.<|im_end|>\n<|im_start|>assistant\n<think>\n\n</think>\n\n"
    "The capital of France is Paris, which lies on the Seine. It has been the country's capital for centuries, and about two million "
    "people live there.<|im_end|>\n"
)

checkpoint, out = sys.argv[1:]
ids = Tokenizer.from_file(os.path.join(checkpoint, "tokenizer.json")).encode(CHAT, add_special_tokens=False).ids
logits, _ = Model.load(checkpoint).forward_full(ids)
os.makedirs(out, exist_ok=True)
np.array(ids, "<i4").tofile(os.path.join(out, "ids.bin"))
logits.astype("<f4").tofile(os.path.join(out, "logits.bin"))
