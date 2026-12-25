#!/usr/bin/env python3
"""A pre-norm decoder (Qwen3, Llama, Gemma 3) on the XDNA2 NPU, from its Hugging Face checkpoint or from its ONNX graph:
scripts/uopgen/targets/xdna_chain.rb plans the launches (int8 weights, a scale a row), rows_design.py builds and runs them,
the host does the attention between them (hostops.c).  MODEL is a checkpoint directory (config.json and safetensors), or
the .onnx file that ONNX Runtime GenAI's exporter makes (onnx-community's), tokenizer.json beside it.

  decoder_xdna.py build MODEL BUILD [--rows 16]
  decoder_xdna.py run MODEL BUILD --prompt "..." [--max-new 64] [--no-spec]
  decoder_xdna.py eval MODEL BUILD --text FILE [--tokens 224]
      # teacher-forced, against the float32 reference (a checkpoint) or onnxruntime on the CPU (an ONNX file)

The tokenizer needs the `tokenizers` package in TOKENIZER_PYTHON (default: this Python)."""
import argparse
import json
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path
import numpy as np
import rows_design
from plamo3_chain import HostBuf, _hostops, lookup

sys.path.insert(0, str(Path(__file__).parent.parent / "hexagon-llm" / "common"))
import llm_reference  # noqa: E402

KB = 16  # positions of a KV cache block (hostops.c)


def quantize(w, bits):
    """symmetric, a scale a row"""
    top = 2 ** (bits - 1) - 1
    s = np.abs(w).max(1) / top
    s[s == 0] = 1.0
    return np.clip(np.round(w / s[:, None]), -top, top).astype(np.int8), s.astype(np.float32)


class Checkpoint:
    """a Hugging Face directory's weights and shape.  w(i, name): layer i's matrix [out, in], fp32"""
    NAMES = {**{x: f"self_attn.{x}_proj" for x in "qkvo"}, **{x: f"mlp.{x}_proj" for x in ("gate", "up", "down")}}

    def __init__(self, path):
        m = self.m = llm_reference.Model.load(path, cache_bytes=0)
        rope = m.cfg.get("rope_parameters") or {}  # the newer configs' place for rope_scaling, which llm_reference refuses
        assert rope.get("rope_type", "default") == "default" and rope.get("rope_theta", m.rope_theta) == m.rope_theta, \
            f"rope_parameters {rope}: only the ONNX file has these tables"
        self.L, self.H, self.nh, self.nkv, self.hd, self.vocab = m.L, m.H, m.nh, m.nkv, m.hd, m.vocab
        self.scale, self.dir, self.weight, self.embed_scale = m.hd ** -0.5, Path(path), m.weight, 1.0
        self.window, self.rope, self.post = (lambda i: 0), (lambda i: 0), lambda i: {}
        self.spec = self.dir / "config.json"
        self.ln = lambda i, n: m.weight(f"model.layers.{i}.{n}.weight")
        self.w = lambda i, n: self.ln(i, self.NAMES[n])
        self.norms = lambda i: (self.ln(i, "input_layernorm") if i < m.L else m.weight("model.norm.weight"),
                                self.ln(i, "post_attention_layernorm") if i < m.L else None)
        self.qk = lambda i: [np.array(self.ln(i, f"self_attn.{x}_norm")) if m.qk_norm else None for x in "qk"]
        self.head, self.embed = lambda: m.weight(m._head), lambda: m.weight("model.embed_tokens.weight")

    def cos_sin(self, rope, pos):
        """the rotation tables' rows for the positions; rope(i) is layer i's rope"""
        f = np.outer(pos, self.m.inv_freq)
        return np.cos(f), np.sin(f)

    def reference(self, ids):
        return self.m.forward_full(ids)[0]


class Onnx:
    """the same from an ONNX file, by the names that xdna_chain_onnx.rb found in it (the plan's model)"""

    def __init__(self, path, model):
        import onnx
        from onnx import numpy_helper
        g = onnx.load(path).graph  # with its external data
        init = {t.name: t for t in g.initializer}
        self.path, self.dir, self.spec, a = path, Path(path).parent, Path(path), model
        self.L, self.H, self.nh, self.nkv, self.hd = len(a["layers"]), a["hid"], a["nh"], a["nkv"], a["hd"]
        self.vocab, self.scale, self.embed_scale = a["vocab"], a["scale"], a["embed_scale"]
        get = lambda n: numpy_helper.to_array(init[n]).astype(np.float32)
        mat = lambda w: get(w["name"]).T if w["t"] else get(w["name"])
        ly = a["layers"]
        self.w = lambda i, n: mat(ly[i]["mats"][n]) if n in ly[i]["mats"] else np.zeros((0, self.H), np.float32)
        self.window, self.rope = lambda i: ly[i]["window"], lambda i: (ly[i]["cos"], ly[i]["sin"])
        self.post = lambda i: {n: get(ly[i][n]) for n in ("post_attn", "post_mlp") if ly[i][n]}
        self.norms = lambda i: (get(ly[i]["attn_norm"]), get(ly[i]["mlp_norm"])) if i < self.L else (get(a["final_norm"]), None)
        self.qk = lambda i: [get(ly[i][x]) if ly[i][x] else None for x in ("qn", "kn")]
        self.head, self.embed = lambda: mat(a["head"]), lambda: get(a["embed"])
        self.tables = {r: tuple(map(get, r)) for r in {self.rope(i) for i in range(self.L)}}

    def cos_sin(self, rope, pos):
        return tuple(t[pos] for t in self.tables[rope])

    def session(self):
        """onnxruntime on the CPU: the file as it is, but if it clips the stream to fp16's range (Gemma 3's leaves it at the
        first token: 1e5) a copy in fp32 without the clips, which neither the original model nor the NPU has"""
        import onnx
        import onnxruntime as ort
        from onnx import numpy_helper
        cpu = {"providers": ["CPUExecutionProvider"]}
        m = onnx.load(self.path, load_external_data=False)
        if not any(n.op_type == "Clip" for n in m.graph.node):
            return ort.InferenceSession(self.path, **cpu)
        m = onnx.load(self.path)
        g, half, full = m.graph, onnx.TensorProto.FLOAT16, onnx.TensorProto.FLOAT
        widen = lambda t: t.CopyFrom(numpy_helper.from_array(numpy_helper.to_array(t).astype(np.float32), t.name))
        for t in g.initializer:
            if t.data_type == half:
                widen(t)
        for n in g.node:
            for a in n.attribute:
                if n.op_type == "Cast" and a.name == "to" and a.i == half:
                    a.i = full
                if a.type == onnx.AttributeProto.TENSOR and a.t.data_type == half:
                    widen(a.t)
            if n.op_type == "Clip":
                n.op_type = "Identity"
                del n.input[1:]
        for v in [*g.input, *g.output, *g.value_info]:
            if v.type.tensor_type.elem_type == half:
                v.type.tensor_type.elem_type = full
        with tempfile.TemporaryDirectory(dir=self.dir) as d:  # beside the model: as large as two of it
            onnx.save(m, f"{d}/m.onnx", save_as_external_data=True, location="weights")
            return ort.InferenceSession(f"{d}/m.onnx", **cpu)

    def reference(self, ids):
        s = self.session()
        T, feed = len(ids), {}
        for i in s.get_inputs():
            if i.name == "input_ids":
                v = np.array([ids], np.int64)
            elif i.name == "attention_mask":
                v = np.ones((1, T), np.int64)
            elif i.name == "position_ids":
                v = np.arange(T, dtype=np.int64)[None]
            else:
                v = np.zeros((1, self.nkv, 0, self.hd), np.float16 if i.type == "tensor(float16)" else np.float32)
            feed[i.name] = v
        return s.run(["logits"], feed)[0][0].astype(np.float32)


class Decoder:
    def __init__(self, path, bdir, maxlen=1024):
        self.pre = rows_design.Launches(bdir, 1)
        D = self.D = self.pre.D
        t = time.time()
        m = self.m = Onnx(path, D.p["model"]) if path.endswith(".onnx") else Checkpoint(path)
        assert D.p["width"] == m.H and set(D.KINDS) == {"rfirst", "rmid", "rlast"} and D.p["input"] >= m.nh * m.hd, "another model's build"
        self.ops, self.NT, self.nb = _hostops(m.hd), D.NT, maxlen // KB + 1
        self.maxlen, self.qkv = maxlen, (m.nh + 2 * m.nkv) * m.hd
        mat = lambda i, *names: quantize(np.concatenate([m.w(i, n) for n in names]), D.BITS)
        norms = [m.norms(i) for i in range(m.L + 1)]
        self.wts = [self.pre.weight("rfirst", {"qkv": mat(0, *"qkv")}, {"next": norms[0][0]})]
        for i in range(m.L):
            last = i + 1 == m.L
            mats = {"o": mat(i, "o"), "gu": mat(i, "gate", "up"), "d": mat(i, "down"),
                    **({"head": quantize(m.head(), D.BITS)} if last else {"qkv": mat(i + 1, *"qkv")})}
            self.wts.append(self.pre.weight("rlast" if last else "rmid", mats, {"mlp": norms[i][1], "next": norms[i + 1][0], **m.post(i)}))
        print(f"weights packed in {time.time() - t:.1f} s, {sum(w.a.size for w in self.wts) / 1e6:.0f} MB", flush=True)
        self.table = np.array(m.embed()) * np.float32(m.embed_scale)
        assert self.qkv % 16 == 0
        self.qk = [m.qk(i) for i in range(m.L)]
        self.cache = [HostBuf(m.nkv * self.nb * 2 * KB * m.hd // 2) for _ in range(m.L)]  # bf16, two an fp32 word
        g = m.dir / "generation_config.json"
        eos = json.loads(g.read_text()).get("eos_token_id", []) if g.exists() else []
        self.eos = {eos} if isinstance(eos, int) else set(eos or [])
        self.pos = 0

    def rows(self, toks):
        """the next len(toks) <= NT positions -> their logits [n, vocab].  The caller moves pos: a draft's rows past it
        are overwritten"""
        m, D, o, n, NT = self.m, self.D, self.ops, len(toks), self.NT
        assert 0 < n <= NT and self.pos + n <= self.maxlen, "the context is full"
        P, a = lambda x: None if x is None else x.ctypes.data, self.pre.ar[0].a
        h = np.zeros((NT, D.HID), np.float32)
        h[:n, :m.H] = self.table[np.asarray(toks)]
        a[D.A_H:D.A_H + h.size] = h.reshape(NT, -1, 16).transpose(1, 0, 2).reshape(-1)
        cs = {}
        for r in {m.rope(i) for i in range(m.L)}:
            c, s = m.cos_sin(r, np.arange(self.pos, self.pos + n))
            cs[r] = np.concatenate([c, c, -s, s], 1).astype(np.float32)
        zero, one = np.zeros(NT, np.float32), np.ones(max(self.qkv, D.KINDS["rlast"]["output"] // NT), np.float32)
        qkv, att = np.empty((n, self.qkv), np.float32), np.empty((n, m.nh * m.hd), np.uint16)
        name = "rfirst"
        for i in range(m.L + 1):
            raw = self.pre.result(0, name, self.pre.start(0, name, self.wts[i]))
            if i == m.L:
                break
            o.finish_rows(P(raw), self.qkv, NT, n, P(zero), P(one), P(qkv), self.qkv)
            rc = o.attn_rows(P(qkv), n, m.nh, m.nkv, m.hd, self.pos, m.window(i), P(cs[m.rope(i)]), *map(P, self.qk[i]),
                             P(self.cache[i].a), self.nb, m.scale, P(att), None, None)
            assert rc == 0, "hostops.c: unsupported attention shape"
            o.stage_blk(P(att), n, NT, m.nh * m.hd, P(a) + D.A_XO * 4)
            name = "rmid" if i + 1 < m.L else "rlast"
        V = D.KINDS["rlast"]["output"] // NT
        out = np.empty((n, V), np.float32)
        o.finish_rows(P(raw), V, NT, n, P(zero), P(one), P(out), V)
        return out[:, :m.vocab]

    def feed(self, toks):
        """tokens from pos on -> the logits of all of them"""
        out = []
        for j in range(0, len(toks), self.NT):
            out.append(self.rows(toks[j:j + self.NT]))
            self.pos += len(out[-1])
        return np.concatenate(out)

    def generate(self, ids, max_new, spec=True):
        """greedy; spec: a pass's free rows check tokens looked up in the text so far.  (tokens, passes)"""
        self.pos = passes = 0
        out = [int(np.argmax(self.feed(ids)[-1]))]
        while len(out) < max_new and out[-1] not in self.eos and self.pos < self.maxlen:
            room = min(self.NT, self.maxlen - self.pos, max_new - len(out)) - 1
            d = lookup(ids + out, room) if spec and room > 0 else []
            L = np.argmax(self.rows([out[-1]] + d), 1)
            passes += 1
            j = 0
            while j < len(d) and L[j] == d[j] and d[j] not in self.eos:
                j += 1
            self.pos += j + 1
            out += d[:j] + [int(L[j])]
        return out, passes


def tokenizer(ckpt, what, x):
    code = ("import json, sys\nfrom tokenizers import Tokenizer\nt = Tokenizer.from_file(sys.argv[1])\nx = json.load(sys.stdin)\n"
            "print(json.dumps(t.encode(x).ids if sys.argv[2] == 'encode' else t.decode(x)))")
    r = subprocess.run([os.environ.get("TOKENIZER_PYTHON", sys.executable), "-c", code, str((Path(ckpt).parent if ckpt.endswith(".onnx") else Path(ckpt)) / "tokenizer.json"), what],
                       input=json.dumps(x), stdout=subprocess.PIPE, text=True, check=True)
    return json.loads(r.stdout)


def cmd_eval(a):
    ids = tokenizer(a.model, "encode", Path(a.text).read_text())[:a.tokens]
    d = Decoder(a.model, a.bdir)
    got = d.feed(ids)
    ref = d.m.reference(ids)

    def ppl(L):
        L = L[:-1].astype(np.float64)
        L -= L.max(1, keepdims=True)
        p = L - np.log(np.exp(L).sum(1, keepdims=True))
        return float(np.exp(-p[np.arange(len(ids) - 1), ids[1:]].mean()))
    c = lambda x: x - x.mean(1, keepdims=True)
    print(f"{len(ids)} tokens: top-1 as the reference's {(got.argmax(1) == ref.argmax(1)).mean():.1%}; perplexity {ppl(got):.3f}, "
          f"the reference's {ppl(ref):.3f}; logit rms error {np.sqrt(((c(got) - c(ref)) ** 2).mean()):.3f} of {c(ref).std():.3f}")


def cmd_run(a):
    ids = tokenizer(a.model, "encode", a.prompt)
    d = Decoder(a.model, a.bdir)
    d.rows([ids[0]])  # the first launches touch the weights' pages
    t0 = time.perf_counter()
    d.pos = 0
    d.feed(ids)
    t1 = time.perf_counter()
    out, passes = d.generate(ids, a.max_new, not a.no_spec)
    dt = time.perf_counter() - t1 - (t1 - t0)
    print(tokenizer(a.model, "decode", out))
    print(f"prompt {len(ids)} tokens in {(t1 - t0) * 1e3:.0f} ms; {len(out)} tokens, {passes} passes of "
          f"{dt / max(passes, 1) * 1e3:.1f} ms: {dt / max(len(out) - 1, 1) * 1e3:.1f} ms/token")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest="cmd", required=True)
    for c in ("build", "run", "eval"):
        p = sp.add_parser(c)
        p.add_argument("model")
        p.add_argument("bdir")
        if c == "build":
            p.add_argument("--rows", type=int, default=16)
        elif c == "run":
            p.add_argument("--prompt", required=True)
            p.add_argument("--max-new", type=int, default=64)
            p.add_argument("--no-spec", action="store_true")
        else:
            p.add_argument("--text", required=True)
            p.add_argument("--tokens", type=int, default=224)
    a = ap.parse_args()
    if a.cmd == "build":
        import aie.iron as iron
        from aie.iron.device import NPU2
        iron.set_current_device(NPU2())
        rows_design.build(a.bdir, a.rows, spec=a.model if a.model.endswith(".onnx") else str(Path(a.model) / "config.json"))
    else:
        (cmd_run if a.cmd == "run" else cmd_eval)(a)


if __name__ == "__main__":
    main()
