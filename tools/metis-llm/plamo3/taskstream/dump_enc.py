"""Pack each task of an ATEX kernel on its own and print its 64-bit words next to its fields."""
import sys, json, re, struct
import axelera.aipu.atex as a
from axelera.aipu.aingine._tasks.pack import pack_aicore_kernel, PackingMode
k = a.from_file(sys.argv[1])
k.memory_pools['l1_0_workspace'].address = int(sys.argv[2], 16)
idx = {n: i for i, n in enumerate(['ddr_input', 'ddr_output', 'l1_0_workspace', 'ddr_constant'])}
lo, hi = (int(v) for v in sys.argv[3:5])
for i, t in enumerate(k.tasks[lo:hi], lo):
    kk = k.model_copy(update={"tasks": [t]})
    (chunk,) = pack_aicore_kernel(kk, mode=PackingMode.SOFTWARE, chunk_size_limit=16384, mempool_indices=idx)
    w = struct.unpack(f"<{len(chunk)//8}Q", chunk)
    d = {kk: v for kk, v in json.loads(t.model_dump_json()).items() if v is not None and kk not in ("extra", "labels", "annotation")}
    print(i, json.dumps(d, separators=(",", ":"))[:300])
    print("   ", " ".join(f"{x:016X}" for x in w[1:]))
