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
CL = int(os.environ.get("PLAMO_CL", "1023"))  # cache slots (the new token is slot CL)
NKV, HD, H = 4, 128, 2560  # kv heads, head dim, hidden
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


def bulk_decode(step, prompts, order, lanes, rows, slots_seen, new, shared=0):
    """Greedy decoding of prompts[order], at most ``lanes`` of them at once, over one shared cache, for run_bulk.py.

    step(spec, want, base) runs one pass of ``rows`` rows whose row r writes its K/V to slot base + r. spec[r] is
    (token, position, text, cache slots the row sees, rows of the pass it sees) or None for a padding row; ``want`` lists the
    rows whose greedy next token step returns, as {row: token}.

    A pass may cover slots in use: the row on such a slot computes again what the slot holds (its token at its position,
    seeing its text's slots before it), so the cache never needs compacting. Each pass takes the run of ``rows`` slots
    with the fewest in use (the first from where the last pass ended), puts one row for every decoding text first, then
    prompt tokens in admission order, on its free slots. A text is admitted while the expected sizes of the texts held fit
    the ``slots_seen`` slots a pass sees. The expected size is the prompt plus half of the new tokens it may get (as many
    as the prompt has, up to ``new``): the texts held are at different points of their output, so together they hold about
    half of it. If every slot is in use, the text admitted last gives up its slots and starts again later, and no text is
    admitted until one finishes.

    ``shared``: the first ``shared`` tokens are the same in every prompt (the chat template's start). A pass of their own
    computes them once into slots 0 .. shared - 1, which every text then sees as its first positions and no text frees
    (their rows are text -1).
    Returns ({text: new tokens}, stats)."""
    import collections

    assert shared <= rows and all(prompts[i][:shared] == prompts[order[0]][:shared] and len(prompts[i]) > shared for i in order)
    head = list(prompts[order[0]][:shared]) if order else []

    def expected(i):
        return len(prompts[i]) - shared + min(new, len(prompts[i])) // 2

    owner = [None] * slots_seen  # slot -> (text, position)
    pending = collections.deque(order)
    live = {}  # text -> {"toks": prompt + output, "slot": slot of each position fed so far}
    outs = {i: [] for i in order}
    ptr = passes = used = redone = evictions = 0
    hold = False  # after an eviction, admit nothing until a text finishes

    def drop(i):
        for c in live.pop(i)["slot"][shared:]:
            owner[c] = None

    if shared:
        step([(head[r], r, -1, [], list(range(r + 1))) if r < shared else None for r in range(rows)], [], 0)
        owner[:shared] = [(-1, q) for q in range(shared)]
        passes, ptr = 1, shared

    while pending or live:
        while pending and len(live) < lanes and not (hold and live):
            i = pending[0]
            if live and sum(expected(j) for j in live) + expected(i) > slots_seen - rows:
                break
            pending.popleft()
            live[i] = {"toks": list(prompts[i]) + outs[i], "slot": list(range(shared))}
        busy = np.convolve(np.array([o is not None for o in owner], int), np.ones(rows, int), "valid")
        if busy.min() == rows:
            i = list(live)[-1]
            drop(i)
            pending.appendleft(i)
            evictions, hold = evictions + 1, True
            continue
        cand = np.flatnonzero(busy == busy.min())
        base = int(cand[np.searchsorted(cand, ptr) % len(cand)])
        free = [r for r in range(rows) if owner[base + r] is None]
        admitted = list(live)
        news = []  # (text, position) of the new rows, in the order they get free slots
        for i in sorted(live, key=lambda i: (len(live[i]["toks"]) - len(live[i]["slot"]) > 1, admitted.index(i))):
            st = live[i]
            k = min(len(st["toks"]) - len(st["slot"]), len(free) - len(news))
            news += [(i, len(st["slot"]) + j) for j in range(k)]
        # the rows whose next token is wanted take the lowest free rows: the head reads one run of rows (run_bulk.py)
        wanted = [(i, p) for i, p in news if p == len(live[i]["toks"]) - 1]
        rest = [x for x in news if x not in set(wanted)]  # noqa: C401 (news is at most a pass of rows)
        at = dict(zip(wanted + rest, free))  # (text, position) -> row
        spec, want = [None] * rows, {}
        for (i, p), r in at.items():
            st = live[i]
            spec[r] = (st["toks"][p], p, i, list(st["slot"]), [at[i, q] for q in range(len(st["slot"]), p + 1)])
            if p == len(st["toks"]) - 1:
                want[r] = i
        for r in range(rows):
            if owner[base + r] is not None:
                i, q = owner[base + r]
                spec[r] = (head[q], q, -1, list(range(q)), [r]) if i < 0 else (live[i]["toks"][q], q, i, live[i]["slot"][:q], [r])
                redone += 1
        got = step(spec, sorted(want), base)
        passes, used = passes + 1, used + len(news)
        for (i, p), r in sorted(at.items(), key=lambda x: x[0][1]):
            live[i]["slot"].append(base + r)
            owner[base + r] = (i, p)
        for r, i in want.items():
            st = live[i]
            t = int(got[r])
            st["toks"].append(t)
            outs[i].append(t)
            if t in STOP or len(outs[i]) >= new:
                drop(i)
                hold = False
        ptr = base + max(free[: len(news)], default=-1) + 1  # the rest of the window was padding: the next pass may start on it
    return outs, {"passes": passes, "rows_per_pass": round(used / max(passes, 1), 1), "redone_per_pass": round(redone / max(passes, 1), 1),
                  "evictions": evictions}  # fmt: skip


def bulk_rows(prompts, choices, slots, new, shared=0, ratio=0.8):
    """The pass width of ``choices`` ({rows: (ms a pass, texts decoding at once)}) that gets ``prompts`` through
    bulk_decode soonest, for run_bulk.py --build auto. It runs the scheduler on a stand-in model that gives each text
    ``ratio`` new tokens for every prompt token of its own: short texts fill a wide pass, long ones are bound by the
    ``slots`` of the cache and only pay for it."""
    want = [max(1, min(new, round(ratio * (len(p) - shared)))) for p in prompts]

    def step(spec, rows, base):
        return {r: STOP[0] if spec[r][1] + 2 - len(prompts[spec[r][2]]) >= want[spec[r][2]] else 0 for r in rows}

    def secs(rows):
        ms, lanes = choices[rows]
        return bulk_decode(step, prompts, list(range(len(prompts))), lanes, rows, slots - rows, new, min(shared, rows))[1]["passes"] * ms

    return min(sorted(choices), key=secs)


def float_greedy(m, name, ids, new):
    """The float reference's greedy continuation of ``ids`` (WORK/float_<name>_<new>.json caches it)."""
    import json

    path = os.path.join(WORK, f"float_{name}_{new}.json")
    if os.path.exists(path):
        return json.load(open(path))
    gen = [int(x) for x in m.greedy(list(ids), new, eos=STOP)[len(ids):]]
    json.dump(gen, open(path, "w"))
    return gen
