"""Medusa draft heads for PLaMo 3 Translate on the NPU (`plamo3_npu.py run --medusa`, `medusa_head.py`), trained on a
CUDA GPU against the NPU build's own int4 weights.

A draft head k (1..K) maps the final-norm hidden state h_t to y = h + silu(W_k h + b_k), and the frozen LM head turns y
into a guess of token t + 1 + k. The NPU runs them in the LM head's graph: a pass's rows and the heads' rows go
through one sweep of the LM head's weights (16 rows cost what 4 do), so drafts for the next pass come for about 0.2 ms.

  medusa_train.py gen OUT.jsonl --n 24000 --wiki-ja P --wiki-en P --web-ja P --web-en P   # the int4 model's translations
  medusa_train.py holdout OTHER.jsonl OUT.jsonl HELD.jsonl       # OTHER's texts (gen with another --seed) not in OUT
  medusa_train.py feats OUT.jsonl FEATS.pt                       # its hidden states at every output position
  medusa_train.py train FEATS.pt[,FEATS2.pt..] HEADS.npz [--k 3] [--epochs 3] [--blocks 2] [--init HEADS.npz --qat]
                                                                 # the heads (W [K, H, H], b [K, H]; with --blocks N,
                                                                 # W [K, N, H, H], b [K, N, H]: N blocks a head)
  medusa_train.py eval FEATS.pt HEADS.npz                        # tokens a pass, chain and tree, offline

Every command takes --checkpoint (pfnet/plamo-3-translate-2b) and --gptq (plamo3_gptq.py --group 0 --head output: the
layer codes NN.npz and head.npz); the GPU model is the checkpoint with those int4 matrices dequantized into it, so the
training targets are the NPU's greedy choices (bf16 targets lose about 0.1 token a pass). The sources are parquet files
with a `text` column (Wikipedia, FineWeb): one paragraph a document, ja->en and en->ja. Needs torch (CUDA),
transformers 4.57 (the checkpoint's remote code), pyarrow.
"""

import argparse
import glob
import json
import math
import os
import random
import sys
import time

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "..", "hexagon-llm", "common"))  # plamo3_reference (shared)
from plamo3_npu import STOP, prompt  # noqa: E402

MATS = {"qkv": "mixer.qkv_proj", "o": "mixer.o_proj", "gu": "mlp.gate_up_proj", "d": "mlp.down_proj"}


def dequant(q, s):
    """GPTQ codes q [out, in] and scales s [in / G, out] -> float32 [out, in]."""
    G = q.shape[1] // s.shape[0]
    return (q.astype(np.float32).reshape(q.shape[0], s.shape[0], G) * s.T[:, :, None]).reshape(q.shape)


def load_model(checkpoint, gptq):
    """The checkpoint on the GPU in bf16, its layer matrices and lm_head replaced by the int4 build's."""
    import torch
    from transformers import AutoModelForCausalLM

    m = AutoModelForCausalLM.from_pretrained(checkpoint, trust_remote_code=True, dtype=torch.bfloat16)
    for i, layer in enumerate(m.model.layers.layers):
        z = np.load(os.path.join(gptq, "%02d.npz" % i))
        for k, path in MATS.items():
            mod = layer.get_submodule(path)
            mod.weight.data = torch.from_numpy(dequant(z[k + "_q"], z[k + "_s"])).to(torch.bfloat16)
    m.lm_head.weight.data = lm_head(gptq).cpu()
    return m.cuda().eval()


def lm_head(gptq):
    import torch

    z = np.load(os.path.join(gptq, "head.npz"))
    return torch.from_numpy(dequant(z["q"], z["s"])).to(torch.bfloat16).cuda()


def paragraphs(path, lo, hi, n, rng, docs_max=200000):
    import pyarrow.parquet as pq

    f, docs = pq.ParquetFile(path), []
    for g in range(f.num_row_groups):
        docs += f.read_row_group(g, columns=["text"]).column("text").to_pylist()
        if len(docs) >= docs_max:
            break
    rng.shuffle(docs)
    out = []
    for doc in docs:
        ps = [p.strip() for p in doc.split("\n") if lo <= len(p.strip()) <= hi and "|" not in p and "http" not in p]
        if ps:
            out.append(rng.choice(ps))
        if len(out) >= n:
            break
    return out


def gen(a):
    """Greedy translations, batched by prompt length; resumes past the lines already in OUT."""
    import torch
    from transformers import AutoTokenizer

    rng = random.Random(a.seed)
    q = a.n // 4
    src = [(p, "en") for path in (a.wiki_ja, a.web_ja) for p in paragraphs(path, 30, 300, q, rng)]
    src += [(p, "ja") for path in (a.wiki_en, a.web_en) for p in paragraphs(path, 60, 700, q, rng)]
    rng.shuffle(src)
    tok = AutoTokenizer.from_pretrained(a.checkpoint, trust_remote_code=True)
    enc = [tok(prompt(s, t)).input_ids for s, t in src]
    order = sorted(range(len(enc)), key=lambda i: len(enc[i]))
    m = load_model(a.checkpoint, a.gptq)
    at = sum(1 for _ in open(a.out)) if os.path.exists(a.out) else 0
    f, t0, ntok = open(a.out, "a"), time.time(), 0
    while at < len(order):
        B = max(4, min(64, 9000 // len(enc[order[at]])))  # the KV cache of a batch within 8 GB
        idx = order[at:at + B]
        L = max(len(enc[i]) for i in idx)
        ids = torch.full((len(idx), L), 3, dtype=torch.long)  # left-padded with <pad>
        att = torch.zeros_like(ids)
        for r, i in enumerate(idx):
            ids[r, L - len(enc[i]):] = torch.tensor(enc[i])
            att[r, L - len(enc[i]):] = 1
        with torch.no_grad():
            out = m.generate(ids.cuda(), attention_mask=att.cuda(), max_new_tokens=int(L * 1.5) + 16, do_sample=False,
                             eos_token_id=list(STOP), pad_token_id=3)
        for r, i in enumerate(idx):
            g = out[r, L:].tolist()
            end = next((j for j, x in enumerate(g) if x in STOP), len(g) - 1)
            ntok += end + 1
            f.write(json.dumps({"ids": enc[i] + g[:end + 1], "p": len(enc[i])}) + "\n")
        f.flush()
        at += len(idx)
        print("%d/%d %d tokens %.0f tokens/s" % (at, len(order), ntok, ntok / (time.time() - t0)), flush=True)


def holdout(a):
    """DATA's texts that no training file has (the same prompt: the text and its direction)."""
    seen = {tuple(d["ids"][:d["p"]]) for f in a.train.split(",") for d in map(json.loads, open(f))}
    lines = open(a.data).readlines()
    keep = [x for x in lines if tuple((d := json.loads(x))["ids"][:d["p"]]) not in seen]
    with open(a.out, "w") as f:
        f.writelines(keep)
    print("%d of %d texts kept, %d are in the training data" % (len(keep), len(lines), len(lines) - len(keep)))


def feats(a):
    """h (bf16 [N, H]): the final norm's output at every position from the prompt's last on; tok (int32 [N, 5]): the
    tokens 1 .. 5 after each (-1 past the end)."""
    import torch

    m = load_model(a.checkpoint, a.gptq)
    cap = {}
    m.lm_head.register_forward_hook(lambda mod, i, o: cap.__setitem__("h", i[0]))
    hs, ts, agree = [], [], 0
    with torch.no_grad():
        for n, line in enumerate(open(a.data)):
            d = json.loads(line)
            ids, first = d["ids"], d["p"] - 1
            lg = m(torch.tensor([ids]).cuda()).logits[0]
            agree += int((lg[first:-1].argmax(-1).cpu() == torch.tensor(ids[first + 1:])).sum())
            hs.append(cap["h"][0, first:len(ids) - 1].cpu())
            T = len(ids) - 1 - first
            t = torch.full((T, 5), -1, dtype=torch.int32)
            for k in range(5):
                nxt = ids[first + 1 + k:]
                t[:min(T, len(nxt)), k] = torch.tensor(nxt[:T], dtype=torch.int32)
            ts.append(t)
            if n % 1000 == 0:
                print(n, flush=True)
    tok = torch.cat(ts)
    print("%d rows; the forward's greedy choice is the generated token at %.4f of them" % (len(tok), agree / len(tok)))
    torch.save({"h": torch.cat(hs), "tok": tok}, a.out)


def fake_int4(w):
    """w as the NPU head holds it (medusa_head.int4_initializer: int4 per output channel, a row of torch's [out, in]),
    gradients passed straight through."""
    s = w.abs().amax(-1, keepdim=True).clamp(min=1e-8) / 7.0
    return w + ((w / s).round().clamp(-8, 7) * s - w).detach()


QAT = False  # train --qat: the heads' weights through fake_int4 (scores too: what the device gets)


def heads_apply(h, W, b, k, c=None, C=None):
    """Head k on h: one block y = h + silu(h W^T + b) (W [K, H, H]), or W [K, N, H, H]'s N blocks one after another. With --cond,
    the first block also takes c [N, k + 1.., R], the table's rows of the tokens known by then (the chosen one, then the heads before's
    guesses): silu(h W^T + sum_j c_j C_kj^T + b), C [K, J, H, R]; C [K, H, R] is J = 1, the chosen token alone."""
    import torch

    blocks = [(W[k], b[k])] if W.dim() == 3 else [(W[k, j], b[k, j]) for j in range(W.shape[1])]
    for j, (w, bias) in enumerate(blocks):
        z = h @ (fake_int4(w) if QAT else w).T + bias
        if c is not None and j == 0:
            Ck = C[k][None] if C.dim() == 3 else C[k][:k + 1]
            for i, m in enumerate(Ck):
                z = z + c[:, i] @ (fake_int4(m) if QAT else m).T
        h = h + torch.nn.functional.silu(z)
    return h


def embedding(checkpoint):
    """the checkpoint's token embedding (bf16, on the CPU)"""
    from safetensors import safe_open

    for f in sorted(glob.glob(os.path.join(checkpoint, "*.safetensors"))):
        with safe_open(f, "pt") as z:
            if "model.embed_tokens.weight" in z.keys():
                return z.get_tensor("model.embed_tokens.weight")
    raise SystemExit("no model.embed_tokens.weight in %s" % checkpoint)


def train(a):
    import torch

    global QAT
    torch.manual_seed(0)
    Wlm = lm_head(a.gptq)
    ds = [torch.load(f) for f in a.feats.split(",")]
    H, T = torch.cat([d["h"] for d in ds]), torch.cat([d["tok"] for d in ds]).long()
    del ds
    # held out: whole texts (a text's rows predict each other's)
    text = torch.cumsum(torch.cat([torch.zeros(1, dtype=torch.long), (T[:-1, 1] < 0).long()]), 0)
    n = int(text[-1]) + 1
    held = torch.zeros(n, dtype=torch.bool)
    held[torch.randperm(n)[:max(1, min(500, n // 20))]] = True
    val, tr = torch.nonzero(held[text])[:, 0], torch.nonzero(~held[text])[:, 0]
    K, D = a.k, H.shape[1]
    shape = (K, a.blocks) if a.blocks > 1 else (K,)
    W = torch.zeros(*shape, D, D, device="cuda")  # zero heads: y = h, the LM head's own guess
    b = torch.zeros(*shape, D, device="cuda")
    if a.init:  # a fine-tune (with --qat: of heads trained in float)
        w = np.load(a.init)
        W, b = torch.from_numpy(w["W"]).cuda(), torch.from_numpy(w["b"]).cuda()
    P = C = E = None
    if a.cond:  # the token table is E P: rows of tokens the data never shows follow from their embeddings
        E = embedding(a.checkpoint)
        E = E / E.float().std()
        P = (torch.randn(D, a.cond, device="cuda") / math.sqrt(D))
        C = torch.zeros(*((K, K) if a.chain else (K,)), D, a.cond, device="cuda")
        if a.init and "table" in w:
            P, C = torch.from_numpy(w["P"]).cuda(), torch.from_numpy(w["C"]).cuda()
        P.requires_grad_(True)
        C.requires_grad_(True)
    W.requires_grad_(True)
    b.requires_grad_(True)
    QAT = a.qat
    params = [W, b] + ([P, C] if a.cond else [])
    BS = 2048
    steps = int(a.epochs * len(tr) / BS)
    opt = torch.optim.AdamW(params, lr=a.lr, weight_decay=0.0)
    sched = torch.optim.lr_scheduler.LambdaLR(opt, lambda s: min(1, s / 100) * 0.5 * (1 + math.cos(math.pi * s / steps)))
    for s in range(steps):
        i = tr[torch.randint(len(tr), (BS,))]
        hs, t = H[i].cuda().float(), T[i].cuda()
        c = (E[T[i, :K if a.chain else 1].clamp(min=0)].cuda().float() @ P) if a.cond else None
        if a.dropout:
            hs = torch.nn.functional.dropout(hs, a.dropout)
        opt.zero_grad()
        loss = 0
        for k in range(K):  # a head and part of the batch at a time: the logits of all would take 5 GB
            count = max(1, int((t[:, k + 1] >= 0).sum()))
            for x in range(0, BS, 512):
                lg = (heads_apply(hs[x:x + 512], W, b, k, c[x:x + 512] if a.cond else None, C).to(torch.bfloat16) @ Wlm.T).float()
                part = torch.nn.functional.cross_entropy(lg, t[x:x + 512, k + 1], ignore_index=-1, reduction="sum") * 0.8 ** k / count
                part.backward(retain_graph=a.cond > 0)
                loss = loss + part.detach()
        opt.step()
        sched.step()
        if s % 500 == 0 or s == steps - 1:
            print("step %d loss %.3f; held-out: %s" % (s, loss.item(), score(
                H[val], T[val], W.detach(), b.detach(), Wlm, (E.cuda().float() @ P.detach()) if a.cond else None,
                C.detach() if a.cond else None)), flush=True)
    more = {}
    if a.cond:
        P = P.detach()
        count = torch.bincount(T[:, 0], minlength=len(E))
        vocab = torch.sort(torch.topk(count, a.vocab).indices).values.numpy()  # the tokens translations use most
        more = dict(vocab=vocab, table=(E.cuda().float() @ P).cpu().numpy().astype(np.float16), C=C.detach().cpu().numpy(),
                    P=P.cpu().numpy())
    np.savez(a.out, W=W.detach().cpu().numpy(), b=b.detach().cpu().numpy(), **more)


def score(H, T, W, b, Wlm, table=None, C=None):
    """Tokens a pass of 4 rows: the chain of the heads' best guesses, and the tree [a1, a2 after a1, b1] (b1 the first
    head's second best), plus each head's top-1 rate."""
    import torch

    sums, n = np.zeros(5), 0
    with torch.no_grad():
        for at in range(0, len(H), 1024):
            h, t = H[at:at + 1024].cuda().float(), T[at:at + 1024].cuda()
            c = None if table is None else table[t[:, :len(W)].clamp(min=0)].float()
            top = [torch.topk(heads_apply(h, W, b, k, c, C).to(torch.bfloat16) @ Wlm.T, 2, -1).indices for k in range(len(W))]
            hit = [(top[k][:, 0] == t[:, k + 1]) & (t[:, k + 1] >= 0) for k in range(len(W))]
            b1 = (top[0][:, 1] == t[:, 1]) & (t[:, 1] >= 0)
            run, ok = torch.zeros(len(h), device="cuda"), torch.ones(len(h), dtype=torch.bool, device="cuda")
            for x in hit[:3]:
                ok = ok & x
                run += ok
            sums += [run.sum().item(), (hit[0].float() + (hit[0] & hit[1]).float() + b1.float()).sum().item(),
                     hit[0].sum().item(), hit[1].sum().item(), hit[-1].sum().item()]
            n += len(h)
    s = sums / n
    return "chain %.3f tree %.3f tokens a pass; heads' top-1 %.3f %.3f %.3f" % (1 + s[0], 1 + s[1], s[2], s[3], s[4])


def evaluate(a):
    import torch

    global QAT
    QAT = a.int4
    d, w = torch.load(a.feats), np.load(a.heads)
    up = {k: torch.from_numpy(w[k]).cuda() for k in ("W", "b", "table", "C") if k in w}
    Wlm = lm_head(a.gptq)
    print(score(d["h"], d["tok"].long(), up["W"], up["b"], Wlm, up.get("table"), up.get("C")))
    if a.trees:
        trees(d["h"], d["tok"].long(), up, Wlm)
        if "vocab" in w:
            print("over the heads' %d tokens:" % len(w["vocab"]))
            trees(d["h"], d["tok"].long(), up, Wlm, vocab=torch.from_numpy(w["vocab"]).long().cuda())


def group_int4(w):
    """w [out, in] as the DSP's int4 GEMM holds it: absmax / 7 per 128 inputs and output"""
    g = w.reshape(w.shape[0], -1, 128)
    s = g.abs().amax(-1, keepdim=True).clamp(min=1e-8) / 7.0
    return ((g / s).round().clamp(-8, 7) * s).reshape(w.shape)


def trees(H, T, up, Wlm, top=8, vocab=None):
    """Tokens a pass when whole texts are decoded with draft trees (a pass starts where the one before stopped), for
    several tree sizes and numbers of heads, the heads as the Hexagon build holds them. Each tree is chosen on the first half of
    the texts and measured on the second."""
    import torch

    W, b, C = up["W"], up["b"], up.get("C")
    W = torch.stack([group_int4(x) for x in W.flatten(0, -3)]).reshape(W.shape)
    C = None if C is None else torch.stack([group_int4(x) for x in C.flatten(0, -3)]).reshape(C.shape)
    K, ranks = len(W), []
    with torch.no_grad():
        for at in range(0, len(H), 2048):
            h, t = H[at:at + 2048].cuda().float(), T[at:at + 2048].cuda()
            c = None if C is None else up["table"][t[:, :K].clamp(min=0)].float()
            r = []
            for k in range(K):
                y = heads_apply(h, W, b, k, c, C).to(torch.bfloat16)
                i = torch.topk(y @ Wlm.T, top, -1).indices if vocab is None else vocab[torch.topk(y @ Wlm[vocab].T, top, -1).indices]
                m = i == t[:, k + 1:k + 2]
                r.append(torch.where(m.any(1), m.float().argmax(1), 99))
            ranks.append(torch.stack(r, 1).cpu())
    R = torch.cat(ranks).numpy()
    ends = np.flatnonzero(T[:, 1].numpy() < 0) + 1  # a text's last row has no token after the next
    texts = [R[x:y] for x, y in zip(np.r_[0, ends[:-1]], ends)]
    half = len(texts) // 2
    fit = np.concatenate(texts[:half])

    def rate(tree):
        passes = tokens = 0
        for x in texts[half:]:
            best = np.zeros(len(x), int)
            for n in tree:
                best = np.maximum(best, np.all(x[:, :len(n)] == np.array(n), 1) * len(n))
            at = 0
            while at < len(x):
                passes += 1
                at += 1 + best[at]
            tokens += len(x)
        return tokens / passes

    print("%d texts, %d tokens; the heads' first guesses %s" % (len(texts) - half, sum(map(len, texts[half:])), (R == 0).mean(0).round(3)))
    for used in range(1, K + 1):
        tree, line = [], []
        for n in range(1, 16):
            # (--chain: a head's guesses follow the best guesses of the heads before it, so only that path has children)
            grow = [q for q in [()] + tree if len(q) < used and not (C is not None and C.dim() == 4 and any(q))]
            new = [q + (r,) for q in grow for r in range(top) if q + (r,) not in tree]
            if not new:
                break
            tree.append(max(new, key=lambda q: np.all(fit[:, :len(q)] == np.array(q), 1).mean()))
            if n in (7, 11, 15):
                line.append("%d: %.3f" % (n, rate(tree)))
            if n == 7:
                seven = list(tree)
        print("%d heads, drafts a pass -> tokens a pass  %s   tree of 7: %s" % (used, "  ".join(line), seven), flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--checkpoint", default=next(iter(glob.glob(os.path.expanduser(
        "~/.cache/huggingface/hub/models--pfnet--plamo-3-translate-2b/snapshots/*"))), None))
    ap.add_argument("--gptq", help="(all but holdout) plamo3_gptq.py --group 0 --head output directory")
    sub = ap.add_subparsers(dest="cmd", required=True)
    g = sub.add_parser("gen")
    g.add_argument("out")
    g.add_argument("--n", type=int, default=24000)
    g.add_argument("--seed", default="b")
    for name in ("wiki-ja", "wiki-en", "web-ja", "web-en"):
        g.add_argument("--" + name, required=True, help="a parquet file with a text column")
    o = sub.add_parser("holdout")
    o.add_argument("data")
    o.add_argument("train", help="the training texts, gen's files separated by commas")
    o.add_argument("out")
    f = sub.add_parser("feats")
    f.add_argument("data")
    f.add_argument("out")
    t = sub.add_parser("train")
    t.add_argument("feats")
    t.add_argument("out")
    t.add_argument("--k", type=int, default=3)
    t.add_argument("--epochs", type=float, default=3)
    t.add_argument("--lr", type=float, default=1e-3)
    t.add_argument("--blocks", type=int, default=1, help="residual blocks a head")
    t.add_argument("--init", help="heads to start from (medusa_train.py train output)")
    t.add_argument("--qat", action="store_true", help="train through the NPU's int4 rounding of the heads' weights")
    t.add_argument("--cond", type=int, default=0, metavar="R",
                   help="heads that also see the token just chosen, through R values a token (saved as table [V, R], C [K, H, R])")
    t.add_argument("--chain", action="store_true", help="--cond: head k also sees the k - 1 guesses before its own")
    t.add_argument("--vocab", type=int, default=32768, help="--cond: how many tokens the heads guess from (the most used; a multiple of 256)")
    t.add_argument("--dropout", type=float, default=0.0, help="on the hidden state, while training")
    e = sub.add_parser("eval")
    e.add_argument("feats")
    e.add_argument("heads")
    e.add_argument("--int4", action="store_true", help="the heads' weights as the NPU holds them")
    e.add_argument("--trees", action="store_true", help="also decode the texts with draft trees of several sizes")
    a = ap.parse_args()
    if a.cmd != "holdout" and not a.gptq:
        ap.error("%s needs --gptq" % a.cmd)
    {"gen": gen, "holdout": holdout, "feats": feats, "train": train, "eval": evaluate}[a.cmd](a)


if __name__ == "__main__":
    main()
