"""Generate DPU convolution blobs from real weights with our decoded layout, run them on the Intel NPU, and check them.

OpenVINO compiles one *template* per chunk shape, with placeholder weights (0.01) and a non-zero bias (the bias
records must exist). The real weights and bias are then written into the template's buffer.Constant.0.constant by
the layout decoded in NOTES.md ("Weight and bias layout"):

  weight fp16 slot (o, i, tap) = 160 + 128 * ceil(cout / 16) + o * R + tap * cin + i,   R = roundup(cin * k * k, 16)
  bias fp32 at byte 332 + 16 * o

Slots count fp16 elements from the start of the constant section; tap = kh * k + kw. Input channels are padded to a
multiple of 16 with zero weights and zero input. A layer larger than one launch holds is split into chunks of input
and output channels; the device computes each chunk without bias, and the host adds the partial sums and the bias.

So OpenVINO still decides the descriptors, tiling and schedule of each template; what this tool writes itself is
every weight and bias value. A wrong slot formula shows up as a numerical mismatch against numpy.

Usage (on the NPU machine):
  OPENVINO_COMPILE_TOOL=~/openvino_git/bin/intel64/Release/compile_tool LD_LIBRARY_PATH=~/ze-loader/lib \
    python gen_conv.py                      # the shape set below, one line per shape
  python gen_conv.py 64,40,1,7,0,1 ...      # cout,cin,k,hin,pad,stride
"""
import collections
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile

import numpy as np

WLIM = 147456  # weights per launch (128 x 128 x 3 x 3 verified)
IMAX = 200704  # input or output elements per launch (256 x 28 x 28 verified)
_CORE = None
_TEMPLATES = {}
_REQS = collections.OrderedDict()
# Imported models held at once. Each holds a device command queue; keeping all 546 of ResNet50's chunks loaded made
# the driver refuse new queues ("driver is not initialized"), so older ones are released.
MAX_MODELS = int(os.environ.get("NPU_GEN_MAX_MODELS", "48"))


def _core():
    global _CORE
    if _CORE is None:
        import openvino as ov
        _CORE = ov.Core()
    return _CORE


def elf_sections(data):
    shoff = struct.unpack_from("<Q", data, 0x28)[0]
    shnum = struct.unpack_from("<H", data, 0x3C)[0]
    shstr = struct.unpack_from("<H", data, 0x3E)[0]
    secs = []
    for i in range(shnum):
        nm, ty, _fl, _addr, off, size, link, _info, _align, _es = struct.unpack_from("<IIQQQQIIQQ", data, shoff + 64 * i)
        secs.append(dict(nm=nm, ty=ty, off=off, size=size, link=link))
    strs = data[secs[shstr]["off"]:]
    for s in secs:
        s["name"] = strs[s["nm"]:].split(b"\0")[0].decode(errors="replace")
    return secs


def relocs(data):
    """(target section, byte offset, symbol, addend) for every rela.* entry."""
    secs = elf_sections(data)
    out = []
    for s in secs:
        if not s["name"].startswith("rela."):
            continue
        symtab = secs[s["link"]]
        strtab = secs[symtab["link"]]
        for k in range(s["size"] // 24):
            r_off, r_info, addend = struct.unpack_from("<QQq", data, s["off"] + 24 * k)
            st_name = struct.unpack_from("<I", data, symtab["off"] + 24 * (r_info >> 32))[0]
            sym = data[strtab["off"] + st_name:].split(b"\0")[0].decode(errors="replace")
            out.append((s["name"][len("rela."):], r_off, sym, addend))
    return out


def compile_template(cin, cout, k, hin, pad, stride):
    """Compile (cached on disk) a conv of this shape with placeholder weights and bias. Returns the blob bytes."""
    from onnx import TensorProto, helper, numpy_helper
    import onnx
    hout = (hin + 2 * pad - k) // stride + 1
    x = helper.make_tensor_value_info("x", TensorProto.FLOAT16, [1, cin, hin, hin])
    y = helper.make_tensor_value_info("y", TensorProto.FLOAT16, [1, cout, hout, hout])
    w = np.full((cout, cin, k, k), 0.01, np.float16)
    b = (np.arange(cout) * 0.25 + 1.0).astype(np.float16)
    node = helper.make_node("Conv", ["x", "W", "B"], ["y"], kernel_shape=[k, k], pads=[pad] * 4, strides=[stride] * 2)
    g = helper.make_graph([node], "conv", [x], [y], [numpy_helper.from_array(w, "W"), numpy_helper.from_array(b, "B")])
    m = helper.make_model(g, opset_imports=[helper.make_opsetid("", 17)])
    m.ir_version = 9
    data = m.SerializeToString()
    d = os.environ.get("NPU_BLOB_CACHE") or os.path.join(tempfile.gettempdir(), "npu_model_blobs")
    os.makedirs(d, exist_ok=True)
    base = os.path.join(d, "dputmpl_%d_%d_%d_%d_%d_%d_%s" % (cin, cout, k, hin, pad, stride, hashlib.sha1(data).hexdigest()[:8]))
    if not os.path.exists(base + ".blob"):
        with open(base + ".onnx", "wb") as f:
            f.write(data)
        tool = os.environ.get("OPENVINO_COMPILE_TOOL") or shutil.which("compile_tool")
        if not tool:
            raise RuntimeError("compile_tool not found: set OPENVINO_COMPILE_TOOL")
        tdir = os.path.dirname(os.path.abspath(tool))
        env = dict(os.environ, LD_LIBRARY_PATH=tdir + ":" + os.environ.get("LD_LIBRARY_PATH", ""))
        r = subprocess.run([tool, "-m", base + ".onnx", "-d", "NPU", "-o", base + ".tmp", "-ip", "FP16", "-op", "FP16"],
                           capture_output=True, text=True, cwd=tdir, env=env)
        if r.returncode != 0:
            raise RuntimeError("compile_tool failed: " + (r.stderr or r.stdout)[-300:])
        os.replace(base + ".tmp", base + ".blob")
        os.remove(base + ".onnx")
    with open(base + ".blob", "rb") as f:
        return f.read()


def template(cin, cout, k, hin, pad, stride):
    """Template blob and the byte positions of every weight and bias slot."""
    key = (cin, cout, k, hin, pad, stride)
    if key not in _TEMPLATES:
        data = compile_template(*key)
        cons = next(s for s in elf_sections(data) if s["name"] == "buffer.Constant.0.constant")
        groups = -(-cout // 16)
        r = -(-(cin * k * k) // 16) * 16
        o, i, t = np.meshgrid(np.arange(cout), np.arange(cin), np.arange(k * k), indexing="ij")
        slot = 160 + 128 * groups + o * r + t * cin + i
        wpos = (cons["off"] + 2 * slot).ravel()
        bpos = cons["off"] + 332 + 16 * np.arange(cout)
        if wpos.max() + 2 > cons["off"] + cons["size"] or bpos.max() + 4 > cons["off"] + cons["size"]:
            raise RuntimeError("decoded slots leave the constant section for %s" % (key,))
        _TEMPLATES[key] = (data, wpos, bpos)
    return _TEMPLATES[key]


def patch(cin, cout, k, hin, pad, stride, w, b):
    """Template for this shape with weights w [cout, cin, k, k] and bias b [cout] written in. Returns blob bytes."""
    data, wpos, bpos = template(cin, cout, k, hin, pad, stride)
    buf = np.frombuffer(data, np.uint8).copy()
    vals = np.ascontiguousarray(w.astype(np.float16).reshape(cout, cin, k * k)).view(np.uint16).ravel()
    idx = wpos[:, None] + np.arange(2)
    buf[idx] = vals.view(np.uint8).reshape(-1, 2)
    bvals = np.asarray(b, np.float32).view(np.uint8).reshape(-1, 4)
    buf[bpos[:, None] + np.arange(4)] = bvals
    return buf.tobytes()


def run(blob, x):
    """Run a blob in-process with one fp16 input. Requests are kept per blob content, at most MAX_MODELS (LRU)."""
    key = hashlib.sha1(blob).digest()
    if key in _REQS:
        _REQS.move_to_end(key)
    else:
        while len(_REQS) >= MAX_MODELS:
            _REQS.popitem(last=False)
        _REQS[key] = _core().import_model(blob, "NPU").create_infer_request()
    out = _REQS[key].infer({0: np.ascontiguousarray(x, np.float16)})
    return np.asarray(next(iter(out.values())), np.float64)


def pick(cout, cin, k, hin, pad, stride):
    """Chunk size (input channels, output channels) per launch."""
    hout = (hin + 2 * pad - k) // stride + 1
    best = (64, 64)
    if k > 1 and hin <= 14:
        return best  # 3x3 at 14x14 and 7x7 gave wrong values with 256-channel chunks; 64 x 64 is verified
    for ci in (256, 128, 64):
        for co in (256, 128, 64):
            ci_, co_ = min(ci, cin), min(co, cout)
            if co_ * ci_ * k * k <= WLIM and ci_ * hin * hin <= IMAX and co_ * hout * hout <= IMAX and ci_ * co_ > best[0] * best[1]:
                best = (ci_, co_)
    return best


def conv(w, b, x, pad, stride, chunk=None):
    """Conv of x [cin, h, h] with w [cout, cin, k, k] and bias b. Returns ([cout, hout, hout] float64, launches)."""
    cout, cin_real, k, _ = w.shape
    hin = x.shape[1]
    hout = (hin + 2 * pad - k) // stride + 1
    cin = -(-cin_real // 16) * 16
    wp = np.zeros((cout, cin, k, k), np.float32)
    wp[:, :cin_real] = w
    xp = np.zeros((cin, hin, hin), np.float32)
    xp[:cin_real] = x
    ci_n, co_n = chunk or pick(cout, cin, k, hin, pad, stride)
    ci_n = -(-ci_n // 16) * 16
    out = np.zeros((cout, hout, hout))
    launches = 0
    whole = ci_n >= cin
    for co in range(0, cout, co_n):
        for ci in range(0, cin, ci_n):
            ko, ki = min(co_n, cout - co), min(ci_n, cin - ci)
            bias = np.asarray(b[co:co + ko], np.float32) if whole else np.zeros(ko, np.float32)
            blob = patch(ki, ko, k, hin, pad, stride, wp[co:co + ko, ci:ci + ki], bias)
            out[co:co + ko] += run(blob, xp[None, ci:ci + ki]).reshape(ko, hout, hout)
            launches += 1
    if not whole:
        out += np.asarray(b, np.float64)[:, None, None]
    return out, launches


def reference(w, b, x, pad, stride):
    cout, _, k, _ = w.shape
    hout = (x.shape[1] + 2 * pad - k) // stride + 1
    xp = np.pad(x.astype(np.float64), ((0, 0), (pad, pad), (pad, pad)))
    ref = np.zeros((cout, hout, hout))
    for i in range(k):
        for j in range(k):
            ref += np.einsum("oc,chw->ohw", w[:, :, i, j].astype(np.float64),
                             xp[:, i:i + stride * hout:stride, j:j + stride * hout:stride])
    return ref + np.asarray(b, np.float64)[:, None, None]


# Shapes the layout was checked on: odd channel counts (padding), 1x1 / 3x3, stride 2, more than 16 output channels,
# and ResNet50 shapes that need chunking.
SHAPES = [(64, 40, 1, 7, 0, 1), (24, 24, 3, 11, 0, 1), (32, 20, 3, 10, 1, 1), (32, 40, 3, 12, 1, 2), (48, 24, 1, 9, 0, 1),
          (16, 3, 3, 16, 1, 1), (64, 64, 3, 56, 1, 1), (256, 64, 1, 56, 0, 1), (128, 256, 1, 56, 0, 2), (512, 512, 3, 7, 1, 1)]


def main():
    shapes = [tuple(int(v) for v in a.split(",")) for a in sys.argv[1:]] or SHAPES
    rng = np.random.default_rng(21)
    bad = 0
    for cout, cin, k, hin, pad, stride in shapes:
        w = (rng.standard_normal((cout, cin, k, k)) * (1.0 / np.sqrt(cin * k * k))).astype(np.float16).astype(np.float32)
        b = (rng.standard_normal(cout) * 0.5).astype(np.float32)
        x = rng.standard_normal((cin, hin, hin)).astype(np.float16).astype(np.float32)
        got, launches = conv(w, b, x, pad, stride)
        ref = reference(w, b, x, pad, stride)
        err = float(np.abs(got - ref).max())
        rel = err / float(np.abs(ref).max())
        ok = rel < 5e-3
        bad += not ok
        print("cout %4d cin %4d k %d hin %3d pad %d stride %d | %3d launches | max err %.4g (ref max %.3g, rel %.2g) %s" % (
            cout, cin, k, hin, pad, stride, launches, err, np.abs(ref).max(), rel, "PASS" if ok else "FAIL"), flush=True)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
