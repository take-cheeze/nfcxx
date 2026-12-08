"""Compile ONNX models to Intel NPU blobs with OpenVINO's compile_tool, and load them in-process.

Blobs are cached on disk by a hash of the serialized model and the IO precision, so a sub-model compiles once.

Environment:
  OPENVINO_COMPILE_TOOL  path to compile_tool (default: compile_tool on PATH)
  NPU_BLOB_CACHE         cache directory (default: <tmp>/npu_model_blobs)
The level-zero loader must be findable (LD_LIBRARY_PATH) for both compile_tool and the OpenVINO Python package.
"""
import hashlib
import os
import shutil
import subprocess
import tempfile

_CORE = None


def core():
    global _CORE
    if _CORE is None:
        import openvino as ov
        _CORE = ov.Core()
    return _CORE


def compile_tool():
    tool = os.environ.get("OPENVINO_COMPILE_TOOL") or shutil.which("compile_tool")
    if not tool:
        raise RuntimeError("compile_tool not found: set OPENVINO_COMPILE_TOOL")
    return tool


def cache_dir():
    d = os.environ.get("NPU_BLOB_CACHE") or os.path.join(tempfile.gettempdir(), "npu_model_blobs")
    os.makedirs(d, exist_ok=True)
    return d


def compile_blob(model, precision="FP16", tag="m"):
    """Compile an onnx.ModelProto for the NPU. Returns the blob path (cached)."""
    data = model.SerializeToString()
    h = hashlib.sha1(data + precision.encode()).hexdigest()[:20]
    base = os.path.join(cache_dir(), "%s_%s" % (tag, h))
    blob = base + ".blob"
    if os.path.exists(blob):
        return blob
    with open(base + ".onnx", "wb") as f:
        f.write(data)
    tool = compile_tool()
    tool_dir = os.path.dirname(os.path.abspath(tool))
    env = dict(os.environ, LD_LIBRARY_PATH=tool_dir + ":" + os.environ.get("LD_LIBRARY_PATH", ""))
    r = subprocess.run([tool, "-m", base + ".onnx", "-d", "NPU", "-o", blob + ".tmp", "-ip", precision, "-op", precision],
                       capture_output=True, text=True, cwd=tool_dir, env=env)
    if r.returncode != 0:
        raise RuntimeError("compile_tool failed for %s: %s" % (tag, (r.stderr or r.stdout)[-400:]))
    os.replace(blob + ".tmp", blob)
    os.remove(base + ".onnx")
    return blob


def load(blob):
    """Import a compiled blob on the NPU. Returns an openvino.CompiledModel."""
    with open(blob, "rb") as f:
        return core().import_model(f.read(), "NPU")
