#!/usr/bin/env python3
"""The values of nfcxx's Hexagon programs on a v68+ board, against numpy: what CI cannot check (no HMX, no qf32 without the SDK).

    board.py build DIR                              # needs numpy, onnx, ruby, HEXAGON_SDK_ROOT, HEXAGON_TOOLCHAIN
    board.py run DIR [--host H] [--port P]          # needs numpy; the board runs onnx-remote-hexagon-worker
    board.py all DIR ...                            # both; --only gemm,attention,state,convnext takes some of the cases

DIR gets small programs with random weights and what they must return. Exit status 1 when a case is off. It takes about 20 s a run.
Each run loads four new programs. A worker that runs out of room for them unloads the others by itself; one built before it had
`unload` fails every run of a new program after some 35, until it is restarted.

  gemm       the int4 GEMM (hmx_q4.rb) at 32, 33, 48 and 64 rows, narrow and wide
  attention  nx_attention (onnx_dsp_ops.rb) at 32 and 64 rows of 6 query heads, 4 key heads: a tile per mask row (1120 keys) and per
             4 rows (256 keys); rows that leave scattered blocks open, one key, every key, and none
  state      caches written by ScatterElements and kept on the DSP: a first call with shape [0, 0] against one with zeros sent
  convnext   Looped ConvNeXt V2 (hexagon_convnext.rb), one block a stage run twice: the map after each stage, and the logits
"""
import argparse
import concurrent.futures
import hashlib
import json
import os
import struct
import subprocess
import sys
import time

import numpy as np

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../..")
CONVNEXT = os.path.join(ROOT, "tools/hexagon-vision/looped_convnext")
COMPILE = os.path.join(ROOT, "tools/hexagon-llm/common/compile_nfcxx.rb")
sys.path[:0] = [os.path.join(ROOT, "tools/hexagon-llm/common"), CONVNEXT]

G, H, K = 4, 6, 128  # key heads, query heads of a key head, head size
SCALE = K ** -0.5


# ***** what the programs must return *****
def softmax(s):
    e = np.exp(s - s.max(-1, keepdims=True))
    return e / e.sum(-1, keepdims=True)


def attend(q, k, mask, v):
    """q [G, H, M, K], k [G, K, N], mask [M, N], v [G, N, K]"""
    return softmax(q @ k[:, None] * np.float32(SCALE) + mask) @ v[:, None]


def make_mask(rng, rows, n):
    """-1e9 where a key is hidden. Row 0 sees one key, row 1 every key, row 2 none, the others some blocks of 32 (first and last
    ones too, odd and even counts), the last of them in part"""
    m = np.full((rows, n), -1e9, np.float32)
    m[0, n // 2 + 5] = m[1] = 0
    for r in range(3, rows):
        blocks = rng.choice(n // 32, rng.integers(1, min(9, n // 32)), replace=False)
        blocks[0] = [0, n // 32 - 1, blocks[0]][r % 3]
        for b in blocks:
            m[r, 32 * b:32 * b + 32] = 0
        m[r, 32 * blocks[-1] + 7:32 * blocks[-1] + 32] = -1e9
    return m


# ***** ONNX models *****
def queries(rng, rows):
    """row 2, which sees no key, asks for nothing: a score is lost in -1e9's rounding (its fp32 step is 64), so any other query's
    result there is the rounding's, not softmax's. All scores 0: the mean over every key's value"""
    q = rng.standard_normal((G, H, rows, K)).astype(np.float32)
    q[:, :, 2] = 0
    return q


def save(path, nodes, ins, outs, inits):
    import onnx
    from onnx import TensorProto as T, helper, numpy_helper
    info = [[helper.make_tensor_value_info(n, T.INT64 if n == "slots" else T.FLOAT, d) for n, d in x] for x in (ins, outs)]
    g = helper.make_graph([helper.make_node(op, i, [o], domain="com.microsoft" if op == "MatMulNBits" else "", **a)
                           for op, i, o, a in nodes], "g", *info, [numpy_helper.from_array(np.asarray(v), n) for n, v in inits.items()])
    onnx.save(helper.make_model(g, opset_imports=[helper.make_opsetid("", 23), helper.make_opsetid("com.microsoft", 1)], ir_version=10), path)


ATTENTION = [("MatMul", ["q", "k1"], "s0", {}), ("Mul", ["s0", "scale"], "s1", {}), ("Add", ["s1", "mask"], "s2", {}),
             ("Softmax", ["s2"], "p", {"axis": -1}), ("MatMul", ["p", "v1"], "y", {})]


def gemm(rng, path, rows, k, n):
    q = rng.integers(-8, 8, (n, k // 128, 128)).astype(np.int8)
    s = (rng.uniform(0.2, 1, (n, k // 128)) / 8 / k ** 0.5).astype(np.float32)
    c = (q + 8).astype(np.uint8)
    save(path, [("MatMulNBits", ["x", "w", "s"], "y", {"K": k, "N": n, "bits": 4, "block_size": 128})],
         [("x", [rows, k])], [("y", [rows, n])], {"w": c[..., ::2] | c[..., 1::2] << 4, "s": s.reshape(-1)})
    x = rng.standard_normal((rows, k)).astype(np.float32)
    w = (q * s.astype(np.float16).astype(np.float32)[..., None]).reshape(n, k)
    return [x], [x.astype(np.float16).astype(np.float32) @ w.T]


def attention(rng, path, rows, n):
    f = lambda *d: rng.standard_normal(d).astype(np.float32)
    q, k, v, mask = queries(rng, rows), f(G, K, n), f(G, n, K), make_mask(rng, rows, n)
    save(path, ATTENTION, [("q", q.shape), ("k1", [G, 1, K, n]), ("mask", mask.shape), ("v1", [G, 1, n, K])], [("y", q.shape)],
         {"scale": np.float32(SCALE)})
    return [q, k[:, None], mask, v[:, None]], [attend(q, k, mask, v)]


def state(rng, path, rows, n, steps=3):
    f = lambda *d: rng.standard_normal(d).astype(np.float32)
    k, v = np.zeros((G, K, n), np.float32), np.zeros((G, n, K), np.float32)
    save(path, [("Reshape", ["slots", "rk"], "sk", {}), ("Expand", ["sk", "ek"], "ik", {}), ("Reshape", ["slots", "rv"], "sv", {}),
                ("Expand", ["sv", "ev"], "iv", {}), ("ScatterElements", ["past_k", "ik", "nk"], "k0", {"axis": 2}),
                ("ScatterElements", ["past_v", "iv", "nv"], "v0", {"axis": 1}), ("Unsqueeze", ["k0", "one"], "k1", {}),
                ("Unsqueeze", ["v0", "one"], "v1", {}), *ATTENTION, ("Identity", ["k0"], "next_past_k", {}),
                ("Identity", ["v0"], "next_past_v", {})],
         [("q", [G, H, rows, K]), ("mask", [rows, n]), ("slots", [rows]), ("nk", [G, K, rows]), ("nv", [G, rows, K]),
          ("past_k", k.shape), ("past_v", v.shape)],
         [("y", [G, H, rows, K]), ("next_past_k", k.shape), ("next_past_v", v.shape)],
         {"scale": np.float32(SCALE), "one": np.int64([1]), "rk": np.int64([1, 1, rows]), "ek": np.int64([G, K, rows]),
          "rv": np.int64([1, rows, 1]), "ev": np.int64([G, rows, K])})
    ins, outs = [], []
    order = rng.permutation(n)
    for i in range(steps):
        slots = np.sort(order[i * rows:(i + 1) * rows])
        q, nk, nv, mask = queries(rng, rows), f(G, K, rows), f(G, rows, K), make_mask(rng, rows, n)
        k[:, :, slots], v[:, slots] = nk, nv
        ins += [q, mask, slots.astype(np.int64), nk, nv]
        outs.append(attend(q, k, mask, v))
    return ins, [*outs, k, v]


# ***** ConvNeXt: a checkpoint folder with random weights, through export.py and build.rb *****
def checkpoint(rng, folder):
    w, f = {}, lambda s, *d: (s * rng.standard_normal(d)).astype(np.float32)
    dims = [96, 192, 384, 768]

    def norm(p, c):
        w[p + "weight"], w[p + "bias"] = 1 + f(0.1, c), f(0.1, c)

    def linear(p, n, *k):
        w[p + "weight"], w[p + "bias"] = f(np.prod(k) ** -0.5, n, *k), f(0.1, n)

    linear("stem.0.", 96, 3, 4, 4)
    norm("stem.1.", 96)
    for s, c in enumerate(dims):
        if s:
            norm("features.%d.0." % (2 * s - 1), c // 2)
            linear("features.%d.1." % (2 * s - 1), c, c // 2, 2, 2)
        p = "features.%d.stage.0." % (2 * s)
        linear(p + "dwconv.", c, 1, 7, 7)
        norm(p + "norm.", c)
        linear(p + "pwconv1.", 4 * c, c)
        w[p + "grn.gamma"], w[p + "grn.beta"] = f(0.3, 1, 1, 1, 4 * c), f(0.1, 1, 1, 1, 4 * c)
        linear(p + "pwconv2.", c, 4 * c)
    norm("head_norm.", 768)
    linear("head.", 1000, 768)
    head, pos = {}, 0
    for k, v in w.items():
        head[k] = {"dtype": "F32", "shape": v.shape, "data_offsets": [pos, pos + v.nbytes]}
        pos += v.nbytes
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, "model.safetensors"), "wb") as o:
        h = json.dumps(head).encode()
        o.write(struct.pack("<Q", len(h)) + h + b"".join(v.tobytes() for v in w.values()))
    with open(os.path.join(folder, "config.json"), "w") as o:
        json.dump({"model_config": {"convnext_version": 2, "kernel_size": 7, "stage_depths": [1] * 4, "stage_repeats": [2] * 4}}, o)


def feature_map(y, shape):
    """the program's map (vectors of 32 channels of two pixels, alternating) -> [H, W, C]"""
    h, _, c = shape
    wp = (h + 1) // 2
    m = np.frombuffer(y.tobytes(), np.float16)[:h * wp * c * 2].reshape(h, wp, c, 2)
    return m.transpose(0, 1, 3, 2).reshape(h, 2 * wp, c)[:, :h].astype(np.float32)


# ***** the cases: name -> (group, builder, arguments, the largest error allowed as a part of the reference's rms) *****
# (about 3 times the largest error measured on a Radxa Dragon Q8B)
CASES = {**{"gemm_%dx%dx%d" % (r, k, n): ("gemm", gemm, (r, k, n), 6e-3) for r in (32, 33, 48, 64) for k, n in ((256, 512), (2048, 4096))},
         **{"attention_%dx%d" % (r, n): ("attention", attention, (r, n), 1.7e-4) for r in (32, 64) for n in (1120, 256)},
         **{"state_%dx%d" % (r, n): ("state", state, (r, n), 1.7e-4) for r, n in ((32, 1120), (64, 1120))}}
STOPS = {3: 3e-2, 6: 3e-2, 9: 3e-2, 12: 3e-2, 0: 1e-2}  # steps of the ConvNeXt program (0: all of it, the logits)


def build(out, groups):
    os.makedirs(out, exist_ok=True)
    jobs = []
    for i, (name, (group, make, args, _)) in enumerate(CASES.items()):
        if group in groups:
            onnx = os.path.join(out, name + ".onnx")
            ins, refs = make(np.random.default_rng(i), onnx, *args)
            np.savez(os.path.join(out, name + ".npz"), **{"i%d" % j: x for j, x in enumerate(ins)}, **{"r%d" % j: x for j, x in enumerate(refs)})
            jobs.append(["ruby", COMPILE, onnx, os.path.join(out, name + ".tghx")])
    if "convnext" in groups:
        import export
        import reference
        rng, folder = np.random.default_rng(99), os.path.join(out, "convnext")
        checkpoint(rng, folder)
        subprocess.run([sys.executable, os.path.join(CONVNEXT, "export.py"), folder, folder], check=True, stdout=subprocess.DEVNULL)
        x, seen = rng.standard_normal((3, 224, 224)).astype(np.float32), []
        logits = reference.forward(*export.load(folder), x, seen)
        for stop in STOPS:
            np.savez(os.path.join(out, "convnext_%d.npz" % stop), i0=x, r0=seen[stop - 1] if stop else logits)
            jobs.append(["ruby", os.path.join(CONVNEXT, "build.rb"), folder, os.path.join(out, "convnext_%d.tghx" % stop)] +
                        (["--stop", str(stop)] if stop else []))

    def compile_one(cmd):
        r = subprocess.run(cmd, capture_output=True, text=True)
        return cmd, r
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        for cmd, r in pool.map(compile_one, jobs):
            if r.returncode:
                sys.exit("%s\n%s%s" % (" ".join(cmd), r.stdout[-2000:], r.stderr[-2000:]))
    print("built %d programs in %s" % (len(jobs), out))


class Board:
    def __init__(self, out, host, port):
        import onnx_remote_client
        self.out, self.failed, self.count = out, 0, 0
        self.cli = onnx_remote_client.Client(host, port, io_timeout=60, keepalive=True)

    def load(self, name, tag=""):
        """The worker keeps the programs it has loaded, under their names: one with a new tag starts from fresh caches"""
        with open(os.path.join(self.out, name + ".tghx"), "rb") as f:
            data = f.read()
        ident = "regress_%s_%s%s" % (name, hashlib.sha1(data).hexdigest()[:12], tag)
        self.cli.load_compiled(ident, data)
        return lambda ins: self.cli.request("run_compiled", ins, artifact_id=ident).outputs

    def data(self, name):
        with np.load(os.path.join(self.out, name + ".npz")) as d:
            return [[d[k] for k in sorted((k for k in d.files if k[0] == c), key=lambda k: int(k[1:]))] for c in "ir"]

    def check(self, what, ok, detail=""):
        self.count += 1
        self.failed += not ok
        print("%s %-36s %s" % ("ok  " if ok else "FAIL", what, detail), flush=True)

    def close(self, what, got, want, limit):
        got = np.asarray(got).reshape(want.shape)
        e = np.abs(got - want).max() / np.sqrt((want.astype(np.float64) ** 2).mean())
        self.check(what, e <= limit, "largest error / rms %.2e (at most %.0e)" % (e, limit))  # (NaN fails too)


def run_case(b, name, group, limit, tag):
    ins, refs = b.data(name)
    if group == "convnext":
        stop, want = int(name.split("_")[1]), refs[0]
        y = np.asarray(b.load(name)([ins[0].reshape(-1)])[0])
        return b.close(name, feature_map(y, want.shape) if stop else y[:1000], want, limit)
    if group != "state":
        call = b.load(name)
        got = [np.asarray(call(ins)[0]) for _ in range(2)]
        b.close(name, got[0], refs[0], limit)
        return b.check(name + " again", got[0].tobytes() == got[1].tobytes(), "the same bits")
    steps = [ins[i:i + 5] for i in range(0, len(ins), 5)]
    *want, k, v = refs
    empty = [np.zeros((0, 0), np.float32)] * 2
    out = {}
    for first in ("zeros", "empty"):
        call, out[first] = b.load(name, "_%s_%s" % (tag, first)), []
        for i, (q, mask, slots, nk, nv) in enumerate(steps):
            sent = i == 0 and first == "zeros"
            y, ck, cv = call([q, mask, slots, nk, nv, *([np.zeros_like(k), np.zeros_like(v)] if sent else empty)])
            out[first].append(np.asarray(y))
            if sent:  # (a cache that was sent comes back)
                wk, wv = np.zeros_like(k), np.zeros_like(v)
                wk[:, :, slots], wv[:, slots] = nk, nv
                b.check(name + " caches of step 0", np.array_equal(np.asarray(ck).reshape(k.shape), wk) and
                        np.array_equal(np.asarray(cv).reshape(v.shape), wv), "the rows sent, zeros elsewhere")
    for i, w in enumerate(want):
        b.close("%s step %d" % (name, i), out["zeros"][i], w, limit)
    b.check(name + " first call [0, 0]", all(x.tobytes() == y.tobytes() for x, y in zip(*out.values())), "the same bits as zeros sent")


def run(b, groups):
    import onnx_remote_client
    tag = "%x" % int(time.time())
    cases = [(n, g, limit) for n, (g, _, _, limit) in CASES.items()] + [("convnext_%d" % s, "convnext", limit) for s, limit in STOPS.items()]
    for name, group, limit in cases:
        if group in groups:
            try:
                run_case(b, name, group, limit, tag)
            except (onnx_remote_client.RemoteError, OSError) as e:
                b.check(name, False, "%s: %s" % (type(e).__name__, e))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=["build", "run", "all"])
    ap.add_argument("dir")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=39520)
    ap.add_argument("--only", default="gemm,attention,state,convnext")
    a = ap.parse_args()
    groups = a.only.split(",")
    if a.cmd != "run":
        build(a.dir, groups)
    if a.cmd != "build":
        b = Board(a.dir, a.host, a.port)
        t = time.time()
        run(b, groups)
        print("%d of %d checks failed, %.0f s" % (b.failed, b.count, time.time() - t))
        sys.exit(b.failed > 0)


if __name__ == "__main__":
    main()
