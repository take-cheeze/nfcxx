"""Extra golden cases for the Ruby port: the mcode codec on a spread of fixtures, and the tiny_emit patchers
that the onnxsim test suite never calls (Add/Sub output scale and zero point, Gemm/MatMul zero point)."""
import glob
import gzip
import hashlib
import json
import os
import sys

OUT = sys.argv[1]
AX = os.path.join(os.environ["ONNXSIM"], "scripts", "axera")
sys.path.insert(0, AX)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mcode  # noqa: E402
import tiny_emit  # noqa: E402
import atexit  # noqa: E402
import recplugin  # noqa: E402
from recplugin import enc, res  # noqa: E402  (writes blobs under REC_OUT)
atexit.unregister(recplugin.dump)

FX = os.path.join(AX, "fixtures")
cases = []


def load(name):
    with gzip.open(os.path.join(FX, name), "rb") as f:
        return f.read()


def canon(records):
    rows = [{k: (v.hex() if isinstance(v, bytes) else v) for k, v in r.items()} for r in records]
    return hashlib.sha256(json.dumps(rows, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def add(module, fn, args, kwargs, call):
    try:
        out = call()
    except Exception as e:  # noqa: BLE001
        cases.append({"module": module, "fn": fn, "args": enc(args), "kwargs": enc(kwargs), "error": type(e).__name__})
        return None
    cases.append({"module": module, "fn": fn, "args": enc(args), "kwargs": enc(kwargs), "result": res(out)})
    return out


# 1. Codec: one fixture per family, small ones first.
fams = {}
for p in sorted(glob.glob(os.path.join(FX, "*.mcode.gz")), key=os.path.getsize):
    fam = os.path.basename(p).split("_")[0]
    if len(fams.setdefault(fam, [])) < 2:
        fams[fam].append(os.path.basename(p))
names = [n for v in fams.values() for n in v][:24]
for n in names:
    mc = load(n)
    if len(mc) > 64 * 1024:
        continue
    lo, hi = mcode.stream_bounds(mc)
    recs = mcode.decode(mc, start=lo, end=hi, **mcode.FULL_RULE)
    assert mcode.encode(recs) == mc[lo:hi]
    add("mcode", "stream_bounds", [mc], {}, lambda: list(mcode.stream_bounds(mc)))
    add("mcode", "decode_digest", [mc], {"full": True}, lambda: canon(recs))
    add("mcode", "decode_digest", [mc], {"full": False},
        lambda: canon(mcode.decode(mc)))                         # default narrow rule and bounds
    add("mcode", "encode_roundtrip", [mc], {}, lambda: mcode.encode(recs) == mc[lo:hi])
    add("mcode", "nonzero_coverage", [mc], {}, lambda: [round(x, 12) if isinstance(x, float) else x
                                                         for x in mcode.nonzero_coverage(mc)])
    add("mcode", "check", [mc], {}, lambda: mcode.check(mc))
# A corrupted stream: overwrite a byte in the middle of the first compressed segment.
for n in names[:6]:
    mc = bytearray(load(n))
    _, segs = mcode.segments(bytes(mc))
    comp = [s for s in segs if 5 in s[2]]
    if not comp:
        continue
    pos, _, tb = comp[0]
    for at in (pos + tb[5] // 2, pos):
        bad = bytearray(mc)
        bad[at] ^= 0x5A
        bad = bytes(bad)
        add("mcode", "check_count", [bad], {}, lambda: len(mcode.check(bad)))

# 2. Patchers without onnxsim tests.
def output_scale_of(mc):
    lo, hi = mcode.stream_bounds(mc)
    recs = mcode.decode(mc, start=lo, end=hi, **mcode.FULL_RULE)
    by = {}
    for r in recs:
        if r["kind"] == "V" and r["verb"] == 0xA1 and r["bank"] == 15 and r["field"] in (96, 112, 128):
            by.setdefault(r["operand"], set()).add(r["field"])
    for op, fs in by.items():
        if fs == {96, 112, 128} and len(op) == 4:
            import struct
            return struct.unpack("<f", op)[0]
    return None


def zp_of(mc, reg, tag):
    lo, hi = mcode.stream_bounds(mc)
    return [r["payload"][-1] for r in mcode.decode(mc, start=lo, end=hi, **mcode.FULL_RULE)
            if r["kind"] == "S" and r["reg"] == reg and r["tag"] == tag]


for pat, fn, zfn in (("add_*two_live*", "emit_add", "patch_add_output_zero_point"),
                     ("sub_*", "patch_sub_output_scale", "patch_sub_output_zero_point")):
    for p in sorted(glob.glob(os.path.join(FX, pat + ".mcode.gz")))[:3]:
        mc = load(os.path.basename(p))
        s = output_scale_of(mc)
        if s is not None:
            add("tiny_emit", fn, [mc, s, 0.0123], {}, lambda: getattr(tiny_emit, fn)(mc, s, 0.0123))
            add("tiny_emit", fn, [mc, s * 3.0, 0.0123], {}, lambda: getattr(tiny_emit, fn)(mc, s * 3.0, 0.0123))
        zs = [z for z in zp_of(mc, 14, 131) if z != 4]
        for z in zs[:1] + [4, 200]:
            add("tiny_emit", zfn, [mc, z, 17], {}, lambda: getattr(tiny_emit, zfn)(mc, z, 17))
zp_fx = []
for p in sorted(glob.glob(os.path.join(FX, "gemm_*.mcode.gz")), key=os.path.getsize) + \
        sorted(glob.glob(os.path.join(FX, "matmul_*.mcode.gz")), key=os.path.getsize):
    if len(zp_fx) >= 4 or os.path.getsize(p) > 6000:
        continue
    z = zp_of(load(os.path.basename(p)), 120, 132)
    if len(z) == 1 and z[0] != 128 and (not zp_fx or zp_fx[-1][0].split("_")[0] != os.path.basename(p).split("_")[0] or len(zp_fx) < 2):
        zp_fx.append((os.path.basename(p), z[0]))
print("zp fixtures", zp_fx)
for name, z0 in zp_fx:
    mc = load(name)
    for z in [z0, 128, (z0 + 1) % 256]:
        add("tiny_emit", "patch_matmul_gemm_output_zero_point", [mc, z, 33], {},
            lambda: tiny_emit.patch_matmul_gemm_output_zero_point(mc, z, 33))
add("tiny_emit", "minmax_scale", [[[0.5, -1.25, 3.0], [], [7.5, 2.0]]], {},
    lambda: tiny_emit.minmax_scale([[0.5, -1.25, 3.0], [], [7.5, 2.0]]))
add("tiny_emit", "minmax_scale", [[[]]], {}, lambda: tiny_emit.minmax_scale([[]]))

json.dump(cases, open(os.path.join(OUT, "extra.json"), "w"), indent=0, sort_keys=True)
print(len(cases), "extra cases;", sum("error" in c for c in cases), "errors")
