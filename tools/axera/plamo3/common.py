"""Settings shared by the PLaMo 3 (pfnet/plamo-3-translate-2b) AX8850 scripts: the checkpoint, the static cache
length, the prompts the layers are calibrated on and the held-out prompts the card runs are checked on."""

import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
AXERA = os.path.dirname(HERE)
sys.path.insert(0, AXERA)  # pulsar2_docker, axcl_session, and the plamo3_* stubs (../hexagon-llm/common)

import plamo3_reference as R  # noqa: E402

SNAP = os.environ.get(
    "PLAMO_SNAP",
    "/mnt/data/cache/huggingface/hub/models--pfnet--plamo-3-translate-2b/snapshots/"
    "355637cc04db67195ba87a97da85eaf1d52a22e8",
)
WORK = os.environ.get("PLAMO_AX_WORK", "/mnt/data/cache/claude-work/ax8850-plamo3")
CL, NKV, HD, H = 1023, 4, 128, 2560  # cache slots (the new token is slot CL), kv heads, head dim, hidden
C = 380  # the massive residual channel, kept as its own input so it gets its own quantization range
STOP = (1, 16)

# calibration: a README passage and three chat prompts; held out: the prompts the card runs are checked on
CALIB = {
    "readme": None,
    "roman": ("The history of the Roman Empire began when Augustus became the first emperor in 27 BC.", "en"),
    "meeting": ("明日の会議は午後三時から始まります。資料を事前に確認してください。", "en"),
    "photo": ("Photosynthesis converts light energy into chemical energy, storing it as glucose in plant cells.", "ja"),
}
HELD_OUT = {
    "tokyo": ("東京は日本の首都であり、人口は世界有数の規模を誇ります。交通網が非常に発達しています。", "en"),
}


def render(messages, target_lang="en"):
    import jinja2

    template = open(os.path.join(SNAP, "chat_template.jinja"), encoding="utf-8").read()
    env = jinja2.Environment()

    def raise_exception(msg):
        raise jinja2.TemplateError(msg)

    env.globals["raise_exception"] = raise_exception
    return env.from_string(template).render(
        messages=messages, add_generation_prompt=True, target_lang=target_lang, tools=None, documents=None,
        bos_token="<|plamo:bos|>", eos_token="<|plamo:bos|>",
    )  # fmt: skip


def tokenizer():
    """The checkpoint's Plamo3Tokenizer, loaded from its file (AutoTokenizer's remote-code path wants torch)."""
    import importlib.util

    spec = importlib.util.spec_from_file_location("tokenization_plamo", os.path.join(SNAP, "tokenization_plamo.py"))
    tp = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(tp)
    return tp.Plamo3Tokenizer(vocab_file=os.path.join(SNAP, "tokenizer.jsonl"))


def prompt_ids(tok, name):
    if name == "readme":
        text = open(os.path.join(AXERA, "llm_pulsar_free", "corpus", "README.md"), encoding="utf-8").read()[:24000]
        return tok(text, add_special_tokens=False)["input_ids"][:512]
    text, lang = {**CALIB, **HELD_OUT}[name]
    return tok(render([{"role": "user", "content": text}], lang), add_special_tokens=False)["input_ids"]


def model():
    return R.Plamo3Reference.from_checkpoint(SNAP)


def traj_path(name):
    return os.path.join(WORK, f"traj_{name}.npz")


def keep_mask():
    return np.arange(H) != C


def float_greedy(m, name, ids, new):
    """The float reference's greedy continuation of ``ids`` (WORK/float_<name>_<new>.json caches it)."""
    import json

    path = os.path.join(WORK, f"float_{name}_{new}.json")
    if os.path.exists(path):
        return json.load(open(path))
    gen = [int(x) for x in m.greedy(list(ids), new, eos=STOP)[len(ids):]]
    json.dump(gen, open(path, "w"))
    return gen
