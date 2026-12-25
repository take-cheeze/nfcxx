#!/usr/bin/env python3
"""PLaMo 3 Translate on a v68+ cDSP (Radxa Dragon Q8B) through onnx-remote-hexagon-worker: export_q8b.py's row-block
programs, one chained run_compiled request per pass over a kept connection, KV caches resident on the device, optional
prompt-lookup drafts (run_phone_spec.generate). The host keeps the embedding; the final norm, the LM head and the argmax run
on the DSP when the last program has them (export_q8b.py --head), and on the host otherwise.

  run_q8b.py CHECKPOINT TGHX_DIR --text "..." [--target English] [--host 100.x.y.z] [--max-new 64] [--no-spec]
             [--max-drafts 8] [--profile] [--check] [--eval-ids IDS]

Tokenizing needs the checkpoint's tokenization_plamo.py (numba, transformers): TOKENIZER_PYTHON names a Python with them.
"""

import argparse
import collections
import glob
import hashlib
import json
import os
import subprocess
import sys
import time

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "common"))

import onnx_remote_client as C  # noqa: E402
import plamo3_reference as R  # noqa: E402
from run_phone_spec import block_inputs, generate  # noqa: E402

STOP = (1, 16)  # <|plamo:bos|>, <|plamo:tag|>


def batch_inputs(emb, spec, rows, cache_len, span):
    """The block inputs for rows of several sequences (programs exported with export_q8b.py --batch, whose block keys take
    the host's mask columns). spec: (sequence, token, position) per row, a sequence's rows contiguous and in position order.
    Sequence s owns cache slots s * span .. s * span + span - 1 (position p at slot s * span + p): a row attends to its own
    sequence's slots before the pass's first row of it, and to its own sequence's rows of the pass up to itself. Padding rows
    attend to themselves only."""
    H = emb.shape[1]
    hidden = np.zeros((rows, H), np.float32)
    pos = np.zeros(rows, np.int64)
    mask = np.full((rows, cache_len + rows), -1e9, np.float32)
    wsel = np.zeros((cache_len, rows), np.float32)
    wmask = np.zeros((cache_len, 1), np.float32)
    first = {}
    for r, (s, t, p) in enumerate(spec):
        first.setdefault(s, p)
        assert 0 <= p < span, f"sequence {s}: position {p} outside its {span} slots"
        hidden[r] = emb[t]
        pos[r] = p
        mask[r, s * span: s * span + first[s]] = 0.0
        for r2 in range(r + 1):
            if spec[r2][0] == s:
                mask[r, cache_len + r2] = 0.0
        wsel[s * span + p, r] = 1.0
        wmask[s * span + p, 0] = 1.0
    for r in range(len(spec), rows):
        mask[r, cache_len + r] = 0.0
    return hidden, pos, mask, wsel, wmask


def slot_mask(mask, wsel, wmask):
    """block_inputs / batch_inputs' mask [rows, C + rows] (the cache's slots before the pass, then the block's rows) in the
    form export_q8b.py's programs take by default [rows, C]: the slots after the pass's writes, where a written slot shows
    what its block row's column did and every other slot what the cache column did."""
    C = wsel.shape[0]
    out = mask[:, :C].copy()
    slots, rows = np.nonzero(wsel)
    out[:, slots] = mask[:, C + rows]
    assert np.array_equal(np.sort(slots), np.nonzero(wmask[:, 0])[0])
    return out


def scatter_inputs(hidden, pos, mask, wsel):
    """The inputs of export_q8b.py --scatter programs from block_inputs' / batch_inputs' (mask as slot_mask gives it): each
    row's cache slot, wslot, instead of wsel / wmask. The rows that write come first; a padding row after them repeats the
    last of them (hidden state, position, mask and slot), so it computes the same keys and values for the same slot."""
    slots, rows = np.nonzero(wsel)
    n = len(rows)
    assert n and sorted(rows) == list(range(n)), "the writing rows must be rows 0 .. n-1"
    wslot = np.zeros(wsel.shape[1], np.int64)
    wslot[rows] = slots
    hidden, pos, mask = hidden.copy(), pos.copy(), mask.copy()
    for x in (hidden, pos, mask, wslot):
        x[n:] = x[n - 1]
    return hidden, pos, mask, wslot


def batch_slot_inputs(emb, spec, rows, cache_len, span, shared=0):
    """batch_inputs for export_q8b.py --scatter programs: hidden, positions, the mask over the slots after the pass's writes,
    wslot; padding rows repeat the last real row (scatter_inputs). The first shared positions are the same tokens in every
    sequence and live once, in sequence 0's slots: a row sees those and its own sequence's from there on. The caches are
    written before they are read, so rows of the pass that feeds the shared tokens may already use them."""
    n = len(spec)
    assert 1 <= n <= rows
    seq, tok, pos = (np.array(x, np.int64) for x in zip(*spec))
    assert (pos < span).all() and ((pos >= shared) | (seq == 0)).all()
    wslot = seq * span + pos
    mask = np.full((rows, cache_len), -1e9, np.float32)
    for r in range(n):
        mask[r, : min(shared, pos[r] + 1)] = 0.0
        mask[r, seq[r] * span + shared: wslot[r] + 1] = 0.0
    mask[n:] = mask[n - 1]
    pad = np.minimum(np.arange(rows), n - 1)
    return emb[tok[pad]].astype(np.float32), pos[pad], mask, wslot[pad]


def shared_prefix(prompts, rows):
    """how many leading tokens all the prompts share (each keeps a token of its own to feed, and one pass must hold them)"""
    if len(prompts) < 2:
        return 0
    n = min(rows, min(len(p) for p in prompts) - 1)
    return next((i for i in range(n) if any(p[i] != prompts[0][i] for p in prompts)), n)


# The draft tree of a --draft-tree pass (programs exported with export_q8b.py --draft-heads): a node is the ranks of the draft
# heads' guesses on its path, (r1, r2) = the second head's r2-th best guess after the first head's r1-th best. In the order they
# are worth a row, chosen on held-out translations (docs in README.md); a pass takes as many as it has rows left.
DRAFT_TREE = [(0,), (0, 0), (1,), (2,), (3,), (0, 1), (1, 0)]
# for three heads trained with --chain, where a head sees the best guesses of the heads before it: only those have children
CHAIN_TREE = [(0,), (0, 0), (1,), (2,), (0, 0, 0), (0, 1), (3,)]


def draft_tree(guesses, room, tree=DRAFT_TREE):
    """guesses [K, topk]: the draft heads' best tokens after the row whose own choice is the next token to feed ->
    (tokens, parents) of up to `room` draft rows; the fed token is row 0, draft i row i + 1, parents are rows"""
    row, tokens, parents = {(): 0}, [], []
    for node in tree:
        if len(tokens) >= room:
            break
        if len(node) > len(guesses) or node[:-1] not in row:
            continue
        row[node] = len(tokens) + 1
        tokens.append(int(guesses[len(node) - 1][node[-1]]))
        parents.append(row[node[:-1]])
    return tokens, parents


def tree_inputs(emb, tokens, parents, positions, slots, seen, rows, cache_len):
    """The inputs of an export_q8b.py --scatter program for a pass whose row r feeds tokens[r] at positions[r] into cache slot
    slots[r] and attends to the slots `seen` (the sequence so far), its ancestors' (parents[r]: a row, or -1) and its own.
    A padding row repeats the last row, slot and all (it computes and writes the same values)."""
    n = len(tokens)
    assert 1 <= n <= rows and len(set(slots)) == n and not set(slots) & set(seen)
    hidden = np.empty((rows, emb.shape[1]), np.float32)
    hidden[:n] = emb[np.asarray(tokens)]
    pos, wslot = np.empty(rows, np.int64), np.empty(rows, np.int64)
    pos[:n], wslot[:n] = positions, slots
    mask = np.full((rows, cache_len), -1e9, np.float32)
    mask[:, seen] = 0.0
    for r in range(n):
        q = r
        while q >= 0:
            assert q == r or q < r
            mask[r, slots[q]] = 0.0
            q = parents[q]
    for x in (hidden, pos, mask, wslot):
        x[n:] = x[n - 1]
    return hidden, pos, mask, wslot


class TreeDecoder:
    """Greedy decoding with draft trees. step(tokens, parents, positions, slots, seen) runs one pass and returns
    [1 + K, rows, topk] token ids: each row's own best tokens, then each draft head's. A pass feeds the token just chosen and a
    tree of the draft heads' guesses after it; the rows on the path of greedy choices stay, so the output is greedy
    decoding's. A sequence's tokens sit in whatever slots were free (self.slots, position by position): the rows of rejected
    drafts are just not seen again and their slots reused. The tokens a new prompt shares with the start of the previous
    sequence (the prompt's template) keep their slots and are not fed again."""

    def __init__(self, step, rows, cache_len, tree=DRAFT_TREE):
        self.step, self.rows, self.cache_len, self.tree = step, rows, cache_len, tree
        self.seq, self.slots = [], []  # the tokens in the cache and their slots
        self.passes = self.prefill_passes = self.reused = 0

    def feed(self, tokens, parents):
        """rows tokens[r] after row parents[r] (-1: after the sequence) -> the pass's token ids, the rows' slots"""
        used = set(self.slots)
        free = [c for c in range(self.cache_len) if c not in used][: len(tokens)]
        assert len(free) == len(tokens), "the sequence does not fit the cache"
        depth = []
        for p in parents:
            depth.append(0 if p < 0 else depth[p] + 1)
        return self.step(tokens, parents, [len(self.seq) + d for d in depth], free, self.slots), free

    def generate(self, prompt, max_new, eos=(), on_prefill=None):
        keep = 0
        while keep < min(len(self.seq), len(prompt) - 1) and self.seq[keep] == prompt[keep]:
            keep += 1
        self.reused += keep
        del self.seq[keep:], self.slots[keep:]
        while len(self.seq) < len(prompt):
            blk = prompt[len(self.seq): len(self.seq) + self.rows]
            ids, slots = self.feed(blk, list(range(-1, len(blk) - 1)))
            self.seq += blk
            self.slots += slots
            self.prefill_passes += 1
        last = len(blk) - 1
        out = [int(ids[0, last, 0])]
        if on_prefill:
            on_prefill()
        while out[-1] not in eos and len(out) < max_new:
            room = min(self.rows, self.cache_len - len(self.slots), max_new - len(out)) - 1
            assert room >= 0, "the sequence does not fit the cache"
            tokens, parents = draft_tree(ids[1:, last], room, CHAIN_TREE if len(ids) == 4 and self.tree is DRAFT_TREE else self.tree)
            tokens, parents = [out[-1]] + tokens, [-1] + parents
            ids, slots = self.feed(tokens, parents)
            self.passes += 1
            last = 0
            while True:
                self.seq.append(tokens[last])
                self.slots.append(slots[last])
                out.append(int(ids[0, last, 0]))
                nxt = [r for r in range(1, len(tokens)) if parents[r] == last and tokens[r] == out[-1]]
                if not nxt or out[-1] in eos:
                    break
                last = nxt[0]
        return out


def generate_loop(call, prompt, rows, cache_len, max_new, steps, eos=()):
    """One sequence on a --loop program (export_q8b.py --loop): call(tokens, positions, iterations) runs it and returns token_out
    per run ([iterations, rows]); tokens / positions None = the device's own (its next_tokens / next_position_ids state).
    The prompt goes in blocks of `rows` (padding rows at position -1); then each call decodes `steps` tokens from row 0, the
    device feeding each token back. Tokens after a stop token are dropped (a call may run past one). -> (tokens, calls)"""
    out, calls, p = [], 0, 0
    tok = None
    for s in range(0, len(prompt), rows):
        blk = prompt[s: s + rows]
        t = np.zeros(rows, np.float32)
        t[: len(blk)] = blk
        pos = np.full(rows, -1, np.int64)
        pos[: len(blk)] = np.arange(s, s + len(blk))
        tok = int(call(t, pos, 1)[0][len(blk) - 1])
        calls += 1
    p = len(prompt)
    out.append(tok)
    t = np.zeros(rows, np.float32)
    t[0] = tok
    pos = np.full(rows, -1, np.int64)
    pos[0] = p
    first = True
    while out[-1] not in eos and len(out) < max_new and p + 1 < cache_len:
        n = min(steps, max_new - len(out), cache_len - 1 - p)
        got = call(t if first else None, pos if first else None, n)
        calls += 1
        first = False
        for x in got[:, 0]:
            out.append(int(x))
            p += 1
            if out[-1] in eos or len(out) >= max_new:
                break
    return out, calls


def generate_batch(step, prompts, batch, rows, span, max_new, eos=(), shared=0):
    """Greedy decoding of several prompts, batch of them at a time, over step(spec) -> the greedy token after each row
    (spec as batch_inputs takes it). Each pass gives every decoding sequence one row first, then fills the rest with
    prompt tokens of sequences still in their prefill; a finished sequence's slots go to the next prompt. A sequence stops
    at eos, at max_new tokens or when its slots are full. The first shared tokens (shared_prefix; step must use
    batch_slot_inputs with the same number) are fed once, by the first sequence. Returns (outputs, passes, rows used)."""
    outs = [[] for _ in prompts]
    pending = list(range(len(prompts)))
    live = {}  # slot group -> [prompt index, known tokens, fed count]
    passes = rows_used = 0
    while pending or live:
        for g in range(batch):
            if g not in live and pending:
                i = pending.pop(0)
                assert len(prompts[i]) < span, f"prompt {i} ({len(prompts[i])} tokens) does not fit {span} slots"
                live[g] = [i, list(prompts[i]), shared if i else 0]
        dec = [g for g, (_, seq, fed) in live.items() if fed >= len(prompts[live[g][0]])]
        pre = [g for g in live if g not in dec]
        spec, take = [], {}
        for g in dec + pre:
            i, seq, fed = live[g]
            k = min(len(seq) - fed, rows - len(spec))
            if k <= 0:
                continue
            take[g] = k
            spec += [(g, seq[fed + j], fed + j) for j in range(k)]
        toks = step(spec)
        passes += 1
        rows_used += len(spec)
        r = 0
        for g, k in take.items():
            i, seq, fed = live[g]
            r += k
            live[g][2] = fed = fed + k
            if fed < len(seq):
                continue  # more of the prompt to feed
            t = int(toks[r - 1])
            seq.append(t)
            outs[i].append(t)
            if t in eos or len(outs[i]) >= max_new or len(seq) >= span:
                del live[g]
    return outs, passes, rows_used


def slot_span(slots, batch):
    """the slots of each of `batch` sequences: whole blocks of 32 keys, the attention kernel's unit"""
    return slots // batch // 32 * 32


def roomy_batch(rows, slots, need):
    """the most sequences at a time that leave each `need` slots (1 when none does)"""
    return max([b for b in range(1, rows + 1) if slot_span(slots, b) >= need], default=1)


def generate_redo(step_for, prompts, batch, rows, slots, max_new, eos=(), shared=0):
    """generate_batch, then the sequences whose slots ran out before eos or max_new again, fewer at a time so that they have
    room. step_for(span) -> the step over groups of that many slots. Returns (outputs, passes, rows used, sequences redone)."""
    span = slot_span(slots, batch)
    outs, passes, used = generate_batch(step_for(span), prompts, batch, rows, span, max_new, eos, shared)
    cut = [i for i, o in enumerate(outs) if len(prompts[i]) + len(o) >= span and len(o) < max_new and o[-1] not in eos]
    b2 = roomy_batch(rows, slots, max([len(prompts[i]) for i in cut], default=0) + max_new)
    if not cut or b2 >= batch:
        return outs, passes, used, 0
    span = slot_span(slots, b2)
    more, p2, u2 = generate_batch(step_for(span), [prompts[i] for i in cut], b2, rows, span, max_new, eos, shared)
    for i, o in zip(cut, more):
        outs[i] = o
    return outs, passes + p2, used + u2, len(cut)


# seconds a pass of the --kv16 programs, a + b * rows, on the Q8B (README.md): what choose_batch weighs passes with
PASS_SECONDS = (0.0485, 0.00193)


def batch_passes(lengths, outs, batch, rows, span, shared=0):
    """The passes generate_batch would take for prompts of these lengths and outputs of outs tokens: the scheduler itself, over a
    stand-in model"""
    ends = [n + k - 2 for n, k in zip(lengths, outs)]  # the position whose row gives the last token
    prompts = [[i + 2] * n for i, n in enumerate(lengths)]  # (a row's token says whose it is; 1 is the stop token)
    return generate_batch(lambda spec: [1 if p >= ends[t - 2] else t for _, t, p in spec], prompts, batch, rows, span,
                          max(outs), {1}, shared)[1]


def choose_batch(lengths, max_new, programs, shared=0, ratio=0.8):
    """The program (rows, cache slots) and batch that should finish these prompts first -> (seconds, rows, slots, batch).
    Outputs are taken as `ratio` tokens a prompt token (at most max_new). Two programs do not fit the DSP together (the weights
    are 1.4 GB each), so this has to be known before loading. Texts expected to run out of slots count twice (generate_redo)."""
    outs = [max(1, min(max_new, round((n - shared) * ratio))) for n in lengths]
    best = []
    for rows, slots in programs:
        for batch in range(4, rows + 1, 4):
            span = slot_span(slots, batch)
            if span > max(lengths):
                passes = batch_passes(lengths, outs, batch, rows, span, shared)
                cut = [i for i, n in enumerate(lengths) if n + outs[i] > span]
                if cut:
                    b2 = roomy_batch(rows, slots, max(lengths[i] for i in cut) + max_new)
                    passes += batch_passes([lengths[i] for i in cut], [outs[i] for i in cut], b2, rows, slot_span(slots, b2), shared)
                best.append((passes * (PASS_SECONDS[0] + PASS_SECONDS[1] * rows), rows, slots, batch))
    assert best, f"no program has slots for a prompt of {max(lengths)} tokens"
    return min(best)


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


def show_events(events):
    """A pass's profile events (--detail), its kernels summed by name; also written to last_pass_events.json"""
    ev = [(e.name, e.detail, e.duration_us) for e in events]
    json.dump(ev, open("last_pass_events.json", "w"))
    other = [(n, d, u) for n, d, u in ev if not n.startswith("call_")]
    for n, d, u in other:
        print(f"  {n:24s} {u:10.0f} us  {d[:80]}")
    agg = collections.Counter()
    for n, d, u in ev:
        if n.startswith("call_"):
            agg[d.split()[-1]] += u
    tot = sum(agg.values())
    print(f"  kernels total {tot / 1e3:.1f} ms; top:")
    for k, u in agg.most_common(25):
        print(f"    {k:40s} {u / 1e3:7.2f} ms")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("checkpoint")
    ap.add_argument("tghx_dir")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=39520)
    ap.add_argument("--rows", default="32", help="the program's rows; a list with --batch auto")
    ap.add_argument("--cache-len", default="256", help="KV slots: export_q8b.py's --cache-len; a list with --batch auto")
    ap.add_argument("--text", default="会議は来週の月曜日に変更されました。")
    ap.add_argument("--target", default="English")
    ap.add_argument("--ids", help="prompt token ids, comma separated (instead of --text)")
    ap.add_argument("--max-new", type=int, default=64)
    ap.add_argument("--no-spec", action="store_true")
    ap.add_argument("--max-drafts", type=int, default=8)
    ap.add_argument("--no-chain", action="store_true")
    ap.add_argument("--skip-load", action="store_true", help="the programs are already loaded in the worker")
    ap.add_argument("--warm", action="store_true",
                    help="the programs have run in this worker already: send no caches (old slots stay masked)")
    ap.add_argument("--detail", action="store_true", help="print every profile event of the last pass")
    ap.add_argument("--profile", action="store_true")
    ap.add_argument("--check", action="store_true",
                    help="compare every step's logits (prompt and output) with the fp32 reference")
    ap.add_argument("--eval-ids", help="teacher-forced top-1 agreement and perplexity over these token ids (.npy or a,b,..)")
    ap.add_argument("--eval-from", type=int, default=0, help="also report top-1 agreement from this position on (the output)")
    ap.add_argument("--no-ref", action="store_true",
                    help="--eval-ids with --draft-tree: compare with the next ids only, without running the fp32 model")
    ap.add_argument("--batch", default=0, type=lambda s: s if s == "auto" else int(s),
                    help="decode this many sequences at once (programs exported with export_q8b.py --batch): each owns "
                         "cache-len / batch slots, a pass packs their rows (one per decoding sequence, prompts fill the rest). "
                         "auto: TGHX_DIR, --rows and --cache-len are comma-separated lists of --scatter programs, and the one "
                         "that should finish these texts first is loaded (choose_batch)")
    ap.add_argument("--block-mask", action="store_true",
                    help="programs exported with --split-scores or --concat-attn: the mask as [rows, cache + rows] (the cache "
                         "before the pass, then the block's rows) instead of over the cache slots after the pass's writes")
    ap.add_argument("--no-share", action="store_true",
                    help="--batch with --scatter: every sequence keeps its own copy of the tokens all prompts start with")
    ap.add_argument("--batch-file", help="--batch: one text per line (default: --text)")
    ap.add_argument("--loop", type=int, default=0,
                    help="programs exported with --loop (one program): decode this many tokens per call on the device, the "
                         "texts one at a time (--batch 1)")
    ap.add_argument("--out-ids", help="--batch: write each sequence's output token ids here (JSON)")
    ap.add_argument("--scatter", action="store_true", help="programs exported with export_q8b.py --scatter (wslot inputs)")
    ap.add_argument("--draft-tree", action="store_true",
                    help="programs exported with export_q8b.py --draft-heads (one program, --scatter): each pass feeds the next "
                         "token and a tree of the draft heads' guesses. --text, --ids or --batch-file, one sequence at a time. "
                         "On a program without draft heads: plain greedy, with the prompts' common start kept")
    ap.add_argument("--ids-file", help="--draft-tree, --batch: prompts as token ids, a JSON list of lists (no tokenizer needed: a board "
                                       "with this script, the checkpoint's config.json and its embedding table runs alone)")
    ap.add_argument("--no-drafts", action="store_true", help="--draft-tree: feed no drafts (plain greedy, for comparison)")
    ap.add_argument("--sim-head-terms", type=int, default=0, help="host LM head quantized like export_q8b's int4 head")
    a = ap.parse_args()
    a.rows, a.cache_len = ([int(x) for x in v.split(",")] for v in (a.rows, a.cache_len))
    batch_prompts = None
    if a.batch:
        texts = [t for t in open(a.batch_file, encoding="utf-8").read().splitlines() if t.strip()] if a.batch_file \
            else [a.text]
        batch_prompts = json.load(open(a.ids_file)) if a.ids_file else \
            [tokenizer_call(a.checkpoint, "encode", prompt(t, a.target)) for t in texts]
    auto = a.batch == "auto"
    if auto:
        dirs = a.tghx_dir.split(",")
        assert a.scatter and len(dirs) == len(a.rows) == len(a.cache_len), "--batch auto: as many --rows and --cache-len as --scatter programs"
        shared = 0 if a.no_share else shared_prefix(batch_prompts, min(a.rows))
        sec, rows, slots, a.batch = choose_batch([len(p) for p in batch_prompts], a.max_new, list(zip(a.rows, a.cache_len)), shared)
        i = list(zip(a.rows, a.cache_len)).index((rows, slots))
        a.tghx_dir, a.rows, a.cache_len = dirs[i], [rows], [slots]
        print(f"program {a.tghx_dir}: {rows} rows, {a.batch} texts at a time (about {sec:.1f} s)", flush=True)
    assert len(a.rows) == len(a.cache_len) == 1, "a list of programs needs --batch auto"
    a.rows, a.cache_len = a.rows[0], a.cache_len[0]

    ref = R.Plamo3Reference.from_checkpoint(a.checkpoint)
    vocab = int(R.load_config(a.checkpoint)["vocab_size"])
    lazy = {}

    # the float32 embedding (~1 GB) and host LM head (~2 GB) only when used: --loop programs and programs that end in the
    # head do those on the device, and loading them anyway put this process past a memory cap

    def emb():
        if "emb" not in lazy:
            lazy["emb"] = ref.w("model.embed_tokens.weight")
        return lazy["emb"]

    def head_T():
        if "head" not in lazy:
            h = np.ascontiguousarray(ref.w("lm_head.weight").T)
            ref._cache.pop("lm_head.weight", None)
            if a.sim_head_terms:
                sys.path.insert(0, os.path.join(HERE, "..", "qwen3"))
                from export_blocks import dequant_g128, quant_g128
                Wr, Wq = h.copy(), np.zeros_like(h)
                for _ in range(a.sim_head_terms):
                    q, s = quant_g128(Wr)
                    d = dequant_g128(q, s)
                    Wq += d
                    Wr -= d
                h = Wq
            lazy["head"] = h
        return lazy["head"]
    nkv, hd, H, L, RW, C_ = ref.nkv, ref.hd, ref.H, ref.L, a.rows, a.cache_len
    first_state = (0, 0) if a.scatter else (nkv, C_, hd)  # the caches start as zeros: the worker needs none sent (shape [0, 0])

    progs, blobs = [], {}
    for path in sorted(glob.glob(os.path.join(a.tghx_dir, "chunk_*.tghx"))):
        base = os.path.basename(path)
        lo, hi = (int(x) for x in base[6:-5].split("_"))
        blob = open(path, "rb").read()
        name = f"{hashlib.sha1(blob).hexdigest()[:10]}_{base}"
        blobs[name] = blob
        progs.append((name, lo, hi))
    covered = [i for _, lo, hi in progs for i in range(lo, hi + 1)]
    assert covered == list(range(L)), f"programs cover layers {covered}"
    cli = C.Client(a.host, a.port, io_timeout=3600.0, keepalive=True)
    t0 = time.time()
    for n, _, _ in progs:
        blob = blobs.pop(n)
        if not a.skip_load:
            cli.load_compiled(n, blob)
    print(f"loaded {len(progs)} programs in {time.time() - t0:.1f}s", flush=True)

    chain = not a.no_chain and len({hi - lo for _, lo, hi in progs}) == 1
    groups = [("+".join(n for n, _, _ in progs), progs[0][1], progs[0][2])] if chain else progs
    level = C.PROFILING_DETAILED if a.detail else C.PROFILING_SUMMARY if a.profile else C.PROFILING_OFF
    last_events = []
    ran = set(n for n, _, _ in groups) if a.warm else set()
    tm = {"rpc": 0.0, "device": 0.0, "head": 0.0}
    per_prog = {}
    all_logits = []

    def run(feeds, n):
        """one pass over the programs with these block inputs (block_inputs' or batch_slot_inputs') -> (logits [n, V] or
        None, the greedy token of each of the first n rows)"""
        if len(feeds) == 4:
            hidden, pos, mask, *sel = feeds
        else:
            hidden, pos, mask, wsel, wmask = feeds
            if not a.block_mask:
                mask = slot_mask(mask, wsel, wmask)
            sel = [wsel, wmask]
            if a.scatter:
                hidden, pos, mask, wslot = scatter_inputs(hidden, pos, mask, wsel)
                sel = [wslot]
        last_events.clear()  # this pass's events, every request's (--no-chain sends one per program)
        for name, lo, hi in groups:
            inputs = [hidden, pos, mask, *sel]
            for _ in range(lo, hi + 1):
                inputs += [np.zeros((0,) if name in ran else first_state, np.float32)] * 2
            ran.add(name)
            tr = time.time()
            resp = cli.request("run_compiled", inputs, artifact_id=name, profiling=level)
            tm["rpc"] += time.time() - tr
            last_events.extend(resp.profile)
            if a.detail and n == 1 and not hasattr(run, "shown"):
                run.shown = 1
                print("outputs", [o.shape for o in resp.outputs], "in bytes", sum(x.nbytes for x in inputs), flush=True)
            for e in resp.profile:
                if e.name == "hexagon_run":
                    prog = e.detail.split()[0] if chain and e.detail else name
                    tm["device"] += e.duration_us / 1e6
                    per_prog[prog] = per_prog.get(prog, 0.0) + e.duration_us / 1e6
            out0 = resp.outputs[0]
            if out0.size == RW:  # the last program ran the LM head: each row's greedy token
                return None, out0.reshape(RW).astype(np.int64)[:n]
            hidden = out0.reshape(RW, H).astype(np.float32)
        th = time.time()
        lg = R.Plamo3Reference.rms(hidden[:n], ref.w("model.norm.weight"), 1.0) @ head_T()
        tm["head"] += time.time() - th
        return lg, lg.argmax(-1)

    def block(tokens, p0):
        lg, toks = run(block_inputs(emb()[np.asarray(tokens)], p0, RW, C_), len(tokens))
        all_logits.append((p0, list(tokens), lg))
        if lg is None:
            lg = np.zeros((len(toks), vocab), np.float32)  # one-hot: argmax(lg[i]) == toks[i]
            lg[np.arange(len(toks)), toks] = 1.0
        return lg

    if a.draft_tree:
        (name, _, _), = groups

        def tree_step(tokens, parents, positions, slots, seen):
            inputs = [*tree_inputs(emb(), tokens, parents, positions, slots, seen, RW, C_)]
            inputs += [np.zeros((0,) if name in ran else first_state, np.float32)] * (2 * L)
            ran.add(name)
            tr = time.time()
            resp = cli.request("run_compiled", inputs, artifact_id=name, profiling=level)
            tm["rpc"] += time.time() - tr
            last_events[:] = resp.profile
            tm["device"] += sum(e.duration_us for e in resp.profile if e.name == "hexagon_run") / 1e6
            out0 = np.asarray(resp.outputs[0])
            # (a program without draft heads returns one token a row: no drafts, plain greedy)
            return out0.reshape(-1, RW, 1 if out0.size == RW else out0.shape[-1]).astype(np.int64)

        dec = TreeDecoder(tree_step, RW, C_, [] if a.no_drafts else DRAFT_TREE)
        if a.eval_ids:  # teacher-forced: the greedy choice after each position against the fp32 model's
            ev = (np.load(a.eval_ids).tolist() if a.eval_ids.endswith(".npy") else [int(x) for x in a.eval_ids.split(",")])[:C_]
            got = []
            for p in range(0, len(ev), RW):
                blk = ev[p: p + RW]
                ids_, slots = dec.feed(blk, list(range(-1, len(blk) - 1)))
                dec.seq += blk
                dec.slots += slots
                got += ids_[0, : len(blk), 0].tolist()
            f = max(a.eval_from - 1, 0)
            # (ids that end in the fp32 model's own greedy output: its choices are the next ids, no fp32 run needed)
            print(f"next id: {int((np.array(got)[f:-1] == np.array(ev)[f + 1:]).sum())} of {len(ev) - 1 - f}", flush=True)
            if a.no_ref:
                return 0
            want = ref.logits(np.asarray(ev)).argmax(-1)
            print(f"output steps: top-1 {int((np.array(got)[f:-1] == want[f:-1]).sum())} of {len(ev) - 1 - f}", flush=True)
            return 0
        texts = ([t for t in open(a.batch_file, encoding="utf-8").read().splitlines() if t.strip()] if a.batch_file
                 else [a.text])
        prompts = (json.load(open(a.ids_file)) if a.ids_file else [[int(x) for x in a.ids.split(",")]] if a.ids else
                   [tokenizer_call(a.checkpoint, "encode", prompt(t, a.target)) for t in texts])
        emb()
        outs, t_dec, t0 = [], 0.0, time.time()
        for pr in prompts:
            t1 = [0.0]
            outs.append(dec.generate(pr, a.max_new, set(STOP), lambda: t1.__setitem__(0, time.time())))
            t_dec += time.time() - t1[0]
        dt = time.time() - t0
        if a.out_ids:
            json.dump(outs, open(a.out_ids, "w"))
        for o in outs[:0 if a.ids_file or a.ids else 4]:
            print("text:", tokenizer_call(a.checkpoint, "decode", o), flush=True)
        n_tok, n_dec = sum(len(o) for o in outs), max(1, sum(len(o) - 1 for o in outs))  # (the prefill gives a first token)
        print(f"{len(outs)} sequences: {n_tok} tokens in {dt:.2f}s ({n_tok / dt:.2f} tokens/s with the prompts); {dec.prefill_passes} "
              f"prefill passes ({dec.reused} prompt tokens kept from the sequence before), {dec.passes} decode passes, "
              f"{t_dec / max(1, dec.passes):.4f} s each: {n_dec / max(1, dec.passes):.2f} tokens a pass, "
              f"{t_dec / n_dec:.4f} s/token ({n_dec / max(t_dec, 1e-9):.2f} tokens/s)", flush=True)
        if a.profile or a.detail:
            pp = dec.passes + dec.prefill_passes
            print(f"per pass: rpc {tm['rpc'] / pp * 1e3:.1f} ms (device {tm['device'] / pp * 1e3:.1f})", flush=True)
        if a.detail:
            show_events(last_events)
        return 0

    if a.loop:
        texts = [t for t in open(a.batch_file, encoding="utf-8").read().splitlines() if t.strip()] if a.batch_file \
            else [a.text]
        prompts = [tokenizer_call(a.checkpoint, "encode", prompt(t, a.target)) for t in texts]
        (name, _, _), = groups
        nst = 2 * L  # the caches' state inputs
        cold = [name not in ran]

        def call(tokens, positions, iters):
            inputs = [tokens if tokens is not None else np.zeros((0,), np.float32),
                      positions if positions is not None else np.zeros((0,), np.int64)]
            inputs += [np.zeros((0,) if not cold[0] else first_state, np.float32)] * nst
            cold[0] = False
            if iters > 1:
                inputs.append(np.array([iters], np.int64))
            tr = time.time()
            resp = cli.request("run_compiled", inputs, artifact_id=name, profiling=level)
            tm["rpc"] += time.time() - tr
            for e in resp.profile:
                if e.name == "hexagon_run":
                    tm["device"] += e.duration_us / 1e6
            return np.asarray(resp.outputs[0]).reshape(iters, RW)

        t0 = time.time()
        outs, calls = [], 0
        for pr in prompts:
            # each text starts on a fresh cache: its prompt's positions overwrite the slots, and the mask hides the rest
            o, c = generate_loop(call, pr, RW, C_, a.max_new, a.loop, set(STOP))
            outs.append(o)
            calls += c
        dt = time.time() - t0
        n_tok = sum(len(o) for o in outs)
        for t, o in zip(texts, outs):
            try:
                print(f"{t} -> {tokenizer_call(a.checkpoint, 'decode', o)}", flush=True)
            except Exception as e:  # noqa: BLE001
                print(f"{t} -> {o} (decode failed: {e})", flush=True)
        if a.out_ids:
            json.dump(outs, open(a.out_ids, "w"))
        print(f"{len(prompts)} sequences, {a.loop} tokens a call: {n_tok} tokens in {dt:.2f}s ({n_tok / dt:.2f} tokens/s), "
              f"{calls} calls; rpc {tm['rpc']:.2f}s (device {tm['device']:.2f})", flush=True)
        return 0

    if a.batch:
        prompts = batch_prompts
        span = C_ // a.batch
        if a.scatter and span >= 32:  # whole blocks of 32 keys, the attention kernel's unit
            span -= span % 32
        shared = shared_prefix(prompts, RW) if a.scatter and not a.no_share else 0
        emb()

        def step_for(span):
            return lambda spec: run(batch_slot_inputs(emb(), spec, RW, C_, span, shared) if a.scatter else
                                    batch_inputs(emb(), spec, RW, C_, span), len(spec))[1]

        t0, redone = time.time(), 0
        if auto:
            outs, passes, rows_used, redone = generate_redo(step_for, prompts, a.batch, RW, C_, a.max_new, set(STOP), shared)
        else:
            outs, passes, rows_used = generate_batch(step_for(span), prompts, a.batch, RW, span, a.max_new, set(STOP), shared)
        dt = time.time() - t0
        n_tok = sum(len(o) for o in outs)
        for t, o in zip([] if a.ids_file else texts, outs):
            try:
                print(f"{t} -> {tokenizer_call(a.checkpoint, 'decode', o)}", flush=True)
            except Exception as e:  # noqa: BLE001
                print(f"{t} -> {o} (decode failed: {e})", flush=True)
        if a.out_ids:
            json.dump(outs, open(a.out_ids, "w"))
        print(f"{len(prompts)} sequences, {a.batch} at a time: {n_tok} tokens in {dt:.2f}s ({n_tok / dt:.2f} tokens/s), "
              f"{passes} passes ({dt / max(1, passes):.3f} s, {rows_used / max(1, passes):.1f} of {RW} rows each)"
              + (f", {redone} redone with more slots" if redone else ""), flush=True)
        if a.profile:
            pp = max(1, passes)
            print(f"per pass: rpc {tm['rpc'] / pp:.3f}s (device {tm['device'] / pp:.3f}, transfer+worker "
                  f"{(tm['rpc'] - tm['device']) / pp:.3f}) + head {tm['head'] / pp:.3f}", flush=True)
        if a.detail:
            show_events(last_events)
        return 0

    if a.eval_ids:
        ev = (np.load(a.eval_ids).tolist() if a.eval_ids.endswith(".npy")
              else [int(x) for x in a.eval_ids.split(",")])[:C_]
        got = np.concatenate([block(ev[p: p + RW], p) for p in range(0, len(ev), RW)])
        want = ref.logits(np.asarray(ev))

        def nll(lg):
            lg = lg[:-1].astype(np.float64)
            lse = np.log(np.exp(lg - lg.max(-1, keepdims=True)).sum(-1)) + lg.max(-1)
            return float(np.mean(lse - lg[np.arange(len(lg)), ev[1:]]))

        agree = float((got.argmax(-1) == want.argmax(-1)).mean())
        ids_only = all(lg is None for _, _, lg in all_logits)  # the device ran the LM head: one-hot rows, no logits
        print(f"eval {len(ev)} tokens: top-1 agreement with fp32 {agree:.3f}" + ("" if ids_only else
              f", perplexity device {np.exp(nll(got)):.3f} vs fp32 {np.exp(nll(want)):.3f}"), flush=True)
        if a.eval_from:
            f = a.eval_from - 1
            ok = got[f:-1].argmax(-1) == want[f:-1].argmax(-1)
            e = np.abs(got[f:-1] - want[f:-1]).max(-1) / np.abs(want[f:-1]).max(-1)
            print(f"output steps: top-1 {int(ok.sum())} of {len(ok)}" + ("" if ids_only else
                  f", logit error median {np.median(e):.4f} worst {e.max():.4f}"), flush=True)
        return 0

    ids = ([int(x) for x in a.ids.split(",")] if a.ids
           else tokenizer_call(a.checkpoint, "encode", prompt(a.text, a.target)))
    assert len(ids) + a.max_new <= C_ - RW, "prompt + output (+ a block of drafts) must fit the cache"
    t_start = time.time()
    t_dec = [0.0]

    def prefilled():
        print(f"prefill {len(ids)} tokens in {time.time() - t_start:.2f}s", flush=True)
        for k in tm:
            tm[k] = 0.0
        per_prog.clear()
        t_dec[0] = time.time()

    out, passes, accepted, drafted = generate(block, ids, RW, C_, a.max_new, set(STOP), not a.no_spec, None,
                                              prefilled, a.max_drafts)
    dt = time.time() - t_dec[0]
    n_dec = max(1, len(out) - 1)  # the first token comes from the prefill
    print(f"generated {out}", flush=True)
    try:
        print("text:", tokenizer_call(a.checkpoint, "decode", out), flush=True)
    except Exception as e:  # noqa: BLE001
        print("decode failed:", e)
    print(f"{len(out)} tokens, {passes} decode passes, {dt:.2f}s decode: {dt / n_dec:.3f} s/token, "
          f"{n_dec / max(dt, 1e-9):.2f} tokens/s, drafts accepted {accepted}/{drafted}", flush=True)
    if a.profile:
        pp = max(1, passes)
        print(f"per pass: rpc {tm['rpc'] / pp:.3f}s (device {tm['device'] / pp:.3f}, transfer+worker "
              f"{(tm['rpc'] - tm['device']) / pp:.3f}) + head {tm['head'] / pp:.3f}", flush=True)
        print("device per program per pass: " + ", ".join(f"{k} {v / pp * 1e3:.0f} ms" for k, v in per_prog.items()),
              flush=True)
    if a.detail:
        show_events(last_events)
    if a.check:
        seq = ids + out
        want = ref.logits(np.asarray(seq[:-1] if out[-1] in STOP else seq))
        # each fed row's logits against the reference at its position; rows of rejected drafts are not on the path
        errs, agree, n = [], 0, 0
        for p0, toks, lg in all_logits:
            for r, t in enumerate(toks):
                p = p0 + r
                if p >= len(want) or seq[p] != t:
                    break
                w = want[p]
                errs.append(float(np.abs(lg[r] - w).max() / np.abs(w).max()))
                if p >= len(ids) - 1:
                    n += 1
                    agree += int(np.argmax(lg[r]) == np.argmax(w))
        e = np.array(errs)
        print(f"check: greedy choices equal to fp32 on {agree} of {n} output steps; logit error median "
              f"{np.median(e):.4f}, worst {e.max():.4f}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
