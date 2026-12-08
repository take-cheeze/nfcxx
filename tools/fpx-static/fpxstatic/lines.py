"""Source lines of SASS instructions, from `nvdisasm -gi` on the program's cubins.

GPU-FPX and the paper's Table V count exceptions per source location (file:line). NVBit
1.8.2's nvbit_get_line_info returns false for CUDA 13.5 cubins here, though they carry
.debug_line and .nv_debug_line_sass, so the table is built offline instead.
"""

import os
import re
import subprocess
import tempfile

_FILE = re.compile(r'^\s*//## File "([^"]+)", line (\d+)')
_FUNC = re.compile(r"^\s*\.text\.(\S+):")
_INSTR = re.compile(r"^\s*/\*([0-9a-f]{4,})\*/")


def line_table(prog, cuda_home=None):
    """{(mangled function, offset): "file:line"} for every instruction with line info."""
    cuda_home = cuda_home or os.environ.get("CUDA_HOME", "/usr/local/cuda")
    out = {}
    with tempfile.TemporaryDirectory() as d:
        subprocess.run([os.path.join(cuda_home, "bin", "cuobjdump"), "-xelf", "all",
                        os.path.abspath(prog)], cwd=d, check=True, capture_output=True)
        for cubin in sorted(os.listdir(d)):
            if not cubin.endswith(".cubin"):
                continue
            text = subprocess.run([os.path.join(cuda_home, "bin", "nvdisasm"), "-gi", "-c",
                                   os.path.join(d, cubin)], check=True, capture_output=True,
                                  text=True).stdout
            func, loc = None, None
            for line in text.splitlines():
                m = _FUNC.match(line)
                if m:
                    func, loc = m.group(1), None
                    continue
                m = _FILE.match(line)
                if m:
                    loc = f"{os.path.basename(m.group(1))}:{m.group(2)}"
                    continue
                m = _INSTR.match(line)
                if m and func and loc:
                    out.setdefault((func, int(m.group(1), 16)), loc)
    return out
