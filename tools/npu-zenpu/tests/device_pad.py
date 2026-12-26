"""The cases of test_npu_pad.py on the NPU: python device_pad.py [name ...], one process, under the NPU's lock."""
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_npu_pad as cases  # noqa: E402  (puts the tools on the path)
import onnx_npu  # noqa: E402
import optimize  # noqa: E402
import pad  # noqa: E402

for name in sys.argv[1:] or cases.CASES:
    m, bounds = cases.case(name)
    p, own, worst = pad.padded(m, bounds), onnx_npu.session(m), 0
    try:
        graph = onnx_npu.compiled(optimize.rewrite(p.model, scales=onnx_npu.scales()))
    except onnx_npu.CompileError as e:
        print("%-24s does not compile: %s" % (name, e), flush=True)
        continue
    for _ in range(4):
        x = cases.arrays(p, {s: int(cases.rng.integers(1, len(v))) for s, v in p.sizes.items()})
        for got, want in zip(p.run(graph, x).values(), own.run(list(p.outputs), x)):
            if want.size:
                off = np.square(got.astype(np.float32) - want).mean() / max(np.square(want).mean(), 1e-4)
                worst = max(worst, float(np.sqrt(off)) if np.isfinite(off) else np.inf)
    print("%-24s %-5s error %.4f" % (name, "ok" if worst < 0.02 else "WRONG", worst), flush=True)
