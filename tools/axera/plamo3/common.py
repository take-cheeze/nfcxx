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
    "library": (
        "The city library will be closed next week while the heating system is repaired. Books that are due during this "
        "period can be returned until the end of the month without a late fee.", "ja"),
    "train": (
        "昨日の大雨の影響で、始発から一部の列車に遅れが出ています。お急ぎのお客様は、振替輸送をご利用ください。運転再開の見込みについては、"
        "駅の案内表示または公式サイトでお知らせします。", "en"),
    "battery": (
        "To extend the life of the battery, avoid leaving the device fully charged for long periods. If you do not plan to "
        "use it for several weeks, store it in a cool, dry place with about half of its charge remaining.", "ja"),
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


def draft_heads(path, n):
    """The first n Medusa heads of medusa_train.py's output: W [n, blocks, H, H] (torch's [out, in]), b [n, blocks, H]."""
    z = np.load(path)
    w, b = z["W"], z["b"]
    if w.ndim == 3:  # one block a head
        w, b = w[:, None], b[:, None]
    assert 1 <= n <= len(w), f"{path} has {len(w)} draft heads, not {n}"
    return w[:n], b[:n]


#: the draft tree of a speculative pass: a node is the ranks of the draft heads' guesses on its path, (r1, r2) = the second
#: head's r2-th best guess after the first head's r1-th best, in the order they are worth a row
DRAFT_TREE = [(0,), (0, 0), (1,), (2,), (3,), (0, 1), (1, 0)]


def draft_tree(guesses, room):
    """guesses [K, topk] token ids -> (tokens, parents) of up to ``room`` draft rows. Row 0 is the fed token; draft i is
    row i + 1, and parents are rows."""
    row, tokens, parents = {(): 0}, [], []
    for node in DRAFT_TREE:
        if len(tokens) < room and len(node) <= len(guesses) and node[:-1] in row:
            row[node] = len(tokens) + 1
            tokens.append(int(guesses[len(node) - 1][node[-1]]))
            parents.append(row[node[:-1]])
    return tokens, parents


def accept(tokens, parents, choices):
    """The rows of a tree pass that greedy decoding keeps: from row 0, while a child holds the row's own choice."""
    path = [0]
    while True:
        nxt = [r for r in range(1, len(tokens)) if parents[r] == path[-1] and tokens[r] == choices[path[-1]]]
        if not nxt:
            return path
        path.append(nxt[0])


def tree_mask(seen, parents, rows):
    """[rows, CL + 1] mask: the cached slots ``seen``, then each row's ancestors in the block and itself; parents[r] is a
    row or -1. Rows past the tree see only themselves."""
    cache = CL + 1 - rows
    mk = np.full((rows, CL + 1), -30.0, np.float32)
    mk[: len(parents), seen] = 0.0
    for r in range(rows):
        q = r
        while q >= 0:
            mk[r, cache + q] = 0.0
            q = parents[q] if q < len(parents) else -1
    return mk


def block_mask(p, rows=1):
    """[rows, CL + 1] mask of the tokens at p .. p + rows - 1: the p cached slots, then the block up to each row."""
    cache = CL + 1 - rows
    mk = np.full((rows, CL + 1), -30.0, np.float32)
    mk[:, :p] = 0.0
    mk[:, cache:][np.tril_indices(rows)] = 0.0
    return mk


def float_greedy(m, name, ids, new):
    """The float reference's greedy continuation of ``ids`` (WORK/float_<name>_<new>.json caches it)."""
    import json

    path = os.path.join(WORK, f"float_{name}_{new}.json")
    if os.path.exists(path):
        return json.load(open(path))
    gen = [int(x) for x in m.greedy(list(ids), new, eos=STOP)[len(ids):]]
    json.dump(gen, open(path, "w"))
    return gen
