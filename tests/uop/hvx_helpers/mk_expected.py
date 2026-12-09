#!/usr/bin/env python3
"""The fork's renderer helpers over a grid of inputs, for test_hvx_helpers.rb: TINYGRAD_ROOT=... mk_expected.py OUT.json.gz

The emitters that take a kernel's UOps are called with stand-ins for them, and the predicates that classify a UOp
(_qf_vec, _hf_div, _hf_exp2_src, _vec_n) are replaced by ones that read the stand-ins, so each emitter sees exactly the widths /
ops the grid names. The fixed helpers are recorded as they are."""
import gzip, json, os, pathlib, random, sys
os.environ.update(DEV="DSP", MOCKDSP="1", HVX_ARCH="v68")
sys.path.insert(0, os.environ["TINYGRAD_ROOT"])
from tinygrad.runtime import ops_dsp as D
from tinygrad.uop.ops import Ops
from tinygrad.dtype import dtypes


class U:  # a UOp stand-in
    def __init__(self, op, n, dtype=dtypes.float32, src=(), **flags):
        self.op, self.n, self.dtype, self.src, self.flags = op, n, dtype, src, flags
    def max_numel(self): return self.n


D._qf_vec = lambda x: x.flags.get("qf", False)
D._hf_div = lambda u: u.flags.get("hfdiv", False)
D._hf_exp2_src = lambda u: (u, None) if u.flags.get("hfexp", False) else None
D._vec_n = lambda u: u.n if u.flags.get("vec", False) else None
vt = lambda n: f"float{n}"
vt2 = lambda dt, n: ("float" if dt == dtypes.float32 else "__fp16") + str(n)
OPS = {"exp2": Ops.EXP2, "recip": Ops.RECIPROCAL, "sqrt": Ops.SQRT, "log2": Ops.LOG2}
rng = random.Random(7)
cases = []
for bar in (1, 0):
    D.HVX_QF_BAR_VOR = bar
    for ws in ([16], [32], [64], [128], [16, 64], [100], [48, 256]):
        cases.append({"fn": "qf_helpers", "widths": ws, "bar_vor": bool(bar), "out": D._qf_helpers([U(Ops.MUL, n, qf=True) for n in ws], vt)})
    for uses in ({"exp2": [16, 64]}, {"recip": [1, 8]}, {"exp2": [8, 16, 64], "recip": [8, 16, 64]}, {"sqrt": [100], "log2": [1, 128]},
                 {"exp2": [1], "recip": [32], "sqrt": [7], "log2": [64, 256]}):
        uops = [U(OPS[k], n) for k, ws in uses.items() for n in ws]
        cases.append({"fn": "qf_math_helpers", "uses": uses, "bar_vor": bool(bar), "out": D._qf_math_helpers(uops, vt2)})
D.HVX_QF_BAR_VOR = 1
cases.append({"fn": "qf_math_helpers", "uses": {"recip": [16]}, "fdiv": True, "bar_vor": True,
              "out": D._qf_math_helpers([U(Ops.FDIV, 16)], vt2)})
for qf16 in (1, 2):
    D.HVX_HF_EXP2 = qf16
    for ws in ([64], [128], [64, 256]):
        cases.append({"fn": "hf_exp2_helpers", "widths": ws, "qf16": qf16 == 1, "out": D._hf_exp2_helpers([U(Ops.EXP2, n, hfexp=True) for n in ws], vt2)})
D.HVX_HF_EXP2 = 1
for mw, fw in (([32], []), ([], [32]), ([16, 64], [64, 128]), ([8], [8, 100])):
    uops = [U(Ops.CMPLT, n, dtypes.bool, (U(Ops.CONST, n),), vec=True) for n in mw] + [U(Ops.TRUNC, n, vec=True) for n in fw]
    cases.append({"fn": "cmp_helpers", "mask": mw, "float": fw, "out": D._cmp_helpers(uops)})
for n in (16, 32, 48, 64, 100, 128, 256):
    cases.append({"fn": "hvx_chunked", "n": n, "out": D._hvx_chunked(n, lambda a, b: f"__f({a}, {b})", ["a", "b"])})
for t, n in (("float32", 32), ("short32", 8), ("__fp1664", 16), ("unsigned int32", 32)):
    cases.append({"fn": "transpose_helper", "t": t, "n": n, "out": D._transpose_helper(t, n)})
for n, stride, span in ((16, 3, 48), (32, 2, 64), (64, 10, 640), (40, 3, 120), (128, 4, 512)):
    rel = tuple(sorted(rng.sample(range(span), n))) if stride == 0 else tuple(min(i * stride, span - 1) for i in range(n))
    cases.append({"fn": "gather_helper", "n": n, "rel": list(rel), "name": f"__tg_gather{n}_0", "t": f"float{n}", "span": span,
                  "out": D._gather_helper(n, rel, f"__tg_gather{n}_0", f"float{n}", span)})
for name, v in (("hmx_wmma", "__fp161024"), ("hmx_t2", "half1024")):
    cases.append({"fn": "hmx_wmma_helper", "name": name, "vt": v, "out": D._hmx_wmma_helper(name, v)})
cases.append({"fn": "hmx_i8_wmma_helper", "name": "hmx_i8", "vts": ["unsigned_char2048", "signed_char1024", "int2048"],
              "out": D._hmx_i8_wmma_helper("hmx_i8", "unsigned_char2048", "signed_char1024", "int2048")})
for n in (1.53592089e-4, 1.0, 1e-5, 0.5, 6.93147182e-1, 1e20, 123456.789):
    cases.append({"fn": "pyfloat", "x": n, "out": str(n)})
import hashlib
hand = pathlib.Path(os.environ["TINYGRAD_ROOT"]) / "test/external/dsp/hand"
fixed = {"QF_LOG2_V": D._QF_LOG2_V, "QF_LOG2_S": D._QF_LOG2_S, "HF_EXP2": D._HF_EXP2, "HF_EXP2_QF16": D._HF_EXP2_QF16, "H2F": D._H2F,
         "QACC": D._QACC, "SF_BARRIER": D._SF_BARRIER, "L2BOX": D._L2BOX,
         "HMX_QADD_HELPERS": D._HMX_QADD_HELPERS, "DW_HVX_HELPERS": D._DW_HVX_HELPERS, "MSDA_CALL": D._MSDA_CALL, "ROWCOPY": D._ROWCOPY,
         "SOFTMAX_H16": D._SOFTMAX_H16, "SOFTMAX_GRP": D._SOFTMAX_GRP, "TRUNCF": D._TRUNCF, "FCMP": D._FCMP,
         "ATTN_SOFTMAX_H": (hand / "attn/attn_softmax.h").read_text(), "HMX_ATTN_H": (hand / "attn/hmx_attn.h").read_text()}
import subprocess
for kb in (256, 1024, 3072):  # (HMX_VTCM_KB is read at import, and tinygrad caches it: a fresh process per value)
    code = "from tinygrad.runtime import ops_dsp as D; import sys; sys.stdout.write(D._HMX_ACC_HELPERS)"
    out = subprocess.run([sys.executable, "-c", code], env={**os.environ, "HMX_VTCM_KB": str(kb), "PYTHONPATH": os.environ["TINYGRAD_ROOT"]},
                         capture_output=True, text=True, check=True).stdout
    cases.append({"fn": "hmx_acc_helpers", "vtcm_kb": kb, "out": out})
cases.append({"fn": "fixed", "sha256": {k: hashlib.sha256(v.encode()).hexdigest() for k, v in fixed.items()}})
with gzip.GzipFile(sys.argv[1], "wb", mtime=0) as f: f.write(json.dumps(cases).encode())
print(len(cases), "cases")
