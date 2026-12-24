#!/usr/bin/env python3
"""One core's int8 GEMM kernel for the card model, with our own task stream (no AxScript / alto passes).

Drop-in for metis_gemm.build(..., cores=1, split=True, pipe=True, psum=True) as a card_build kernel:
- input  [2M, K/64, 64] int8: row 2m = row m's hi part, 2m + 1 its lo part;
- consts: the weights blocked [P][N/64][K/P][64] (metis_gemm.blocked of the core's share), then the DPU constants
  (1/254 and 2^-12 as f32 vectors; axm_graph.merge_sharded keeps the pool's tail after the weights);
- output [M, N/64, 64] fp16 = (x_hi + x_lo / 254) W * 2^-12, the K parts (K over 64 tiles) summed on the card.

Schedule (hardware tokens, not alto's wait-every-block): block t (flat over K parts and column blocks) programs the
IMC once MVMEXE of t-1 has finished (MVMEXE -> MVMPRG token), the task handler only waits for IFDW to release a
weight slot before the next prefetch, and for the ODR at the end of an output pass. Outputs over the L1 budget
(the LM head) go out in passes of `ch` column blocks through two L1 buffers.

    python gen_card.py K N M OUT_DIR      # N = one core's columns
"""

import argparse
import json
import subprocess
import zipfile
from pathlib import Path

import numpy as np

OUT_SCALE, SPLIT_LO = 2.0**-12, 254.0
L1_TOP = 0x18400000  # a core's L1 ends here (each core sees its own L1 at 0x18000000)
L1_MAX = 3 * 1024 * 1024  # our L1 budget (alto's largest workspace seen: 3.1 MB)
OUT_L1 = 1536 * 1024  # bytes for the two output pass buffers together
MAX_TILES = 64


def parts_of(K):
    KB = K // 64
    return next(p for p in range(-(-KB // MAX_TILES), KB + 1) if KB % p == 0)


def blocked(W):
    K, N = W.shape
    P = parts_of(K)
    return np.ascontiguousarray(W.reshape(P, K // P, N // 64, 64).transpose(0, 2, 1, 3))


def dpu_consts():
    return np.concatenate([np.full(64, 1.0 / SPLIT_LO, np.float32), np.full(64, OUT_SCALE, np.float32)]).tobytes()


def A(pool, off):
    return {"memory_pool_name": pool, "offset": int(off)}


def dma(ch, *transfers):
    return {"type": "start_dma", "ch_idx": ch, "transfers": [{"src": s, "dst": d, "size": int(n)} for s, d, n in transfers]}


def poll(ch):
    return {"type": "poll_dma", "ch_idx": ch}


def cmd(target, fmt, produce=(), consume=(), **kw):
    return {"type": "command", "target": target,
            "payload": {"id": 0, "format": fmt, "tokens": {"produce": list(produce), "consume": list(consume)},
                        "triggers": {}, "config": {}, **kw}}


def linear(target, off, length, **tok):
    return cmd(target, "linear", mem_baseaddr=A("l1", off), compression=False, length=int(length), **tok)


def defb(target, off, mem_offset, dim_ptr, loop_ptr, bsize, **tok):
    return cmd(target, "def_based", mem_baseaddr=A("l1", off), pad_val=0, mask_start=0, mask_end=64,
               mem_offset=int(mem_offset), ring_buf_size=0, dim_def_ptr=dim_ptr, loop_def_ptr=loop_ptr, num_dim=2,
               vect_dim=1, vtrsp_mode=0, pad_mode=False, mem_bsize=int(bsize), **tok)


def instr(target, payload):
    return {"type": "instruction", "target": target, "offset": 0, "payload": payload}


def dim(o, w, s):
    return {"format": "dim_def", "dim_offset": o, "dim_width": w, "mem_stride": s}


def loop(n):
    return {"format": "loop_def", "inner_length": 1, "inner_stride": 0, "outer_length": n, "outer_stride": 1}


def token(mode, *targets):
    return {"type": "token", "mode": mode, "targets": list(targets)}


# DPU microcode (from alto's output for metis_gemm's split DPU block): src 0 = MVM stream (hi, then lo),
# 18 = IFD1 constants (init), 17 = IFD1 data in / the output stream; r64 = 1/254, r65 = 2^-12
DPU_HEAD = [{"format": "rfs_move_op", "opcode": 0, "dst": 64, "src0": 18, "rfs": False},
            {"format": "rfs_move_op", "opcode": 0, "dst": 65, "src0": 18, "rfs": False},
            {"format": "rfs_move_op", "opcode": 0, "dst": 32, "src0": 0, "rfs": False},
            {"format": "three_input_op", "opcode": 2, "dst": 33, "src0": 0, "src1": 64, "src2": 32}]
DPU_PLAIN = DPU_HEAD + [{"format": "two_input_op", "opcode": 4, "dst": 17, "src0": 33, "src1": 65}]  # out = a * s
DPU_ACC = DPU_HEAD + [{"format": "three_input_op", "opcode": 2, "dst": 17, "src0": 33, "src1": 65, "src2": 17}]  # + prev


def plan(K, N, M):
    P, NB, R = parts_of(K), N // 64, 2 * M
    KP = K // P
    WB = KP * 64
    ch = NB if M * NB * 128 <= OUT_L1 else max(d for d in range(1, NB + 1) if NB % d == 0 and 2 * M * d * 128 <= OUT_L1)
    nbuf = 1 if ch == NB else 2
    assert P == 1 or ch == NB, "the K-part sum keeps the whole output in L1"
    lay = {"C": 0, "W": 512}
    lay["O"] = lay["W"] + 2 * WB
    lay["I"] = lay["O"] + nbuf * M * ch * 128
    size = (lay["I"] + R * K + 63) // 64 * 64
    assert size <= L1_MAX, (K, N, M, size)
    return P, NB, R, KP, WB, ch, nbuf, lay, size


def tasks_for(K, N, M):
    P, NB, R, KP, WB, ch, nbuf, lay, l1_size = plan(K, N, M)
    KBP = KP // 64
    G = max(1, KBP // 8)
    tg = KBP // G
    assert tg * G == KBP and K % 64 == 0 and N % 64 == 0
    T = []
    # input: R rows of K bytes, in pieces of <= 512 KB on channels 0 / 1
    piece = 512 * 1024
    offs = list(range(0, R * K, piece))
    for i, off in enumerate(offs):
        if i >= 2:
            T += [poll(i % 2)]
        T += [dma(i % 2, (A("ddr_input", off), A("l1", lay["I"] + off), min(piece, R * K - off)))]
    T += [poll(i % 2) for i in range(min(2, len(offs)))]
    NT = P * NB  # blocks: t = p NB + j, weights at t WB
    T += [dma(2, (A("ddr_constant", 0), A("l1", lay["W"]), WB))]
    if NT > 1:
        T += [dma(3, (A("ddr_constant", WB), A("l1", lay["W"] + WB), WB))]
    T += [dma(0, (A("ddr_constant", NT * WB), A("l1", lay["C"]), 512)), poll(0)]
    T += [instr("m_mvmexe", [{"a_s": 0, "a_u_pw": 0, "a_t_pw": g, "wb_u_pw": tg - 1, "wb_t_pw": 0} for g in range(G)])]
    if G > 1:
        T += [instr("m_iau", [{"opcode": 1, "rfs": False, "dst": 0, "src0": 10, "src1": 0}]
                    + [{"opcode": 4, "rfs": False, "dst": g, "src0": g - 1, "src1": 10} for g in range(1, G)]
                    + [{"opcode": 1, "rfs": False, "dst": 9, "src0": G - 1, "src1": 9}])]
    T += [instr("m_dpu", DPU_PLAIN + (DPU_ACC if P > 1 else []))]
    rowb = ch * 128  # bytes of a row of an output pass buffer
    odims = [dim(0, M, rowb), dim(0, 2, 64), loop(M), loop(2)]
    T += [instr("m_odr", odims)]
    if P > 1:
        T += [instr("m_ifd_1", odims)]
        # IFD0 reads K part p of each input row: dims [rows][vectors p KBP .. (p+1) KBP]
        ifd0 = [dim(0, R, K), dim(0, KBP, 64), loop(R), loop(KBP)]
        for p in range(1, P):
            ifd0 += [dim(0, R, K), dim(p * KBP, (p + 1) * KBP, 64)]
        T += [instr("m_ifd_0", ifd0)]
    passes = NB // ch
    for t in range(NT):
        p, j = divmod(t, NB)
        q, jj = divmod(j, ch)
        slot = t % 2
        w = lay["W"] + slot * WB
        obuf = lay["O"] + (q % nbuf) * M * rowb
        T += [poll(2 + slot)]
        for g in range(G):
            last = g == G - 1
            T += [linear("m_ifd_w", w + g * tg * 4096, tg * 64, produce=["sw"] if last else [])]
            T += [cmd("m_mvmprg", "standard", produce=["m_mvmexe"] if last else [],
                      consume=["m_mvmexe"] if (g == 0 and t > 0) else [],
                      a_s=0, a_u_pw=0, a_t_pw=g, wb_u_pw=tg - 1, wb_t_pw=0)]
        if P == 1:
            T += [linear("m_ifd_0", lay["I"], R * KBP)]
        else:
            T += [defb("m_ifd_0", lay["I"], 0, 0 if p == 0 else 4 + 2 * (p - 1), 2, R * K)]
        T += [cmd("m_mvmexe", "standard", consume=["m_mvmprg"], produce=["m_mvmprg"] if t < NT - 1 else [],
                  loop_start=0, loop_len=G, loop_iter=R)]
        T += [cmd("m_iau", "standard", loop_start=0, loop_len=G + 1, loop_iter=R) if G > 1 else cmd("m_iau", "bypass")]
        T += [linear("m_ifd_1", lay["C"], 8)]
        if p > 0:  # the output so far, through IFD1 into the DPU's add
            T += [defb("m_ifd_1", obuf, 128 * jj, 0, 2, M * rowb)]
        d0 = 0 if p == 0 else len(DPU_PLAIN)
        T += [cmd("m_dpu", "standard", init_start=d0, init_len=2, loop_start=d0 + 2, loop_len=3, loop_iter=M)]
        pass_end = jj == ch - 1 and p == P - 1
        T += [defb("m_odr", obuf, 128 * jj, 0, 2, M * rowb, produce=["sw"] if pass_end else [])]
        T += [token("consume", "m_ifd_w")]  # weight slot free
        if t + 2 < NT:
            T += [dma(2 + slot, (A("ddr_constant", (t + 2) * WB), A("l1", w), WB))]
        if pass_end:
            T += [token("consume", "m_odr")]
            if q > 0:
                T += [poll(1)]  # previous pass's output copy (it used the other buffer)
            if passes == 1:
                T += [dma(1, (A("l1", obuf), A("ddr_output", 0), M * N * 2))]
            else:  # one transfer a row (DDR rows are N wide), at most 16 a DMA task
                for m0 in range(0, M, 16):
                    if m0:
                        T += [poll(1)]
                    T += [dma(1, *[(A("l1", obuf + m * rowb), A("ddr_output", m * N * 2 + q * rowb), rowb)
                                   for m in range(m0, min(M, m0 + 16))])]
    T += [poll(1)]
    return T, l1_size


SOURCE_HEAD = ("#include <utils.h>\n#include <stdint.h>\n#include <stdbool.h>\n#include <stddef.h>\n"
               "#include <task_handler.h>\n#include <token_manager.h>\n#include <module.h>\n#include <datapath.h>\n"
               "#include <log.h>\n#include <encoding.h>\n#include <ctf_trace_utils.h>\n#include <cfunc_handler.h>\n"
               "#include <c2c.h>\n\n// Kernel interfaces\n\n")


def build(W, M, out_dir):
    """W [K, N] int8 (one core's columns). Writes OUT_DIR/model.axm (default type, one kernel) and returns it."""
    import axelera.aipu.atex.omega as atex
    from axelera.aipu.aingine._aicore_kernel.render import AICoreKernelRenderConfig, render_aicore_kernel

    K, N = W.shape
    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    const = blocked(W).tobytes() + dpu_consts()
    tasks, l1_size = tasks_for(K, N, M)
    name = "ai_core_kernel_0"

    def pool(mem, size, address=None):
        return {"memory": mem, "size": int(size), "depth": 1, "alignment": 64, "address": address, "buffers": {}}
    k = atex.AICoreKernel.model_validate({
        "name": name, "target": "aicore_0", "functions": {},
        "memory_pools": {"ddr_input": pool("ddr", 2 * M * K), "ddr_output": pool("ddr", M * N * 2),
                         "l1": pool("l1", l1_size, L1_TOP - l1_size), "ddr_constant": pool("ddr", len(const))},
        "tasks": tasks})
    (out / "tasks.json").write_text(k.model_dump_json(exclude_none=True))
    cfg = AICoreKernelRenderConfig(function_name=name, variable_prefix=name + "_", enable_dcache=True,
                                   enable_kernel_profiling_log=True, packed_tasks_external_section=".dea_memory",
                                   packed_tasks_local_size_limit=0,  # every task stream in DDR, not code memory
                                   data_external_attributes='__attribute__((section(".dea_memory_cpu")))')
    f = render_aicore_kernel(k, cfg)
    (out / f"{name}.c").write_text(SOURCE_HEAD + f.source)
    subprocess.run(["axkernelcc", "-o", str(out / f"{name}.elf"), "-t", "omega-aicore", str(out / f"{name}.c")],
                   check=True, capture_output=True)
    model = {"name": name, "type": "default", "version": "5.0", "generation": "omega",
             "memory_pools": [
                 {"name": "ddr_input", "size": 2 * M * K, "alignment": 64, "memory": "ddr", "depth": 1,
                  "buffer_types": ["input"]},
                 {"name": "ddr_output", "size": M * N * 2, "alignment": 64, "memory": "ddr", "depth": 1,
                  "buffer_types": ["output"]},
                 {"name": "ddr_constant", "size": len(const), "alignment": 64, "memory": "ddr", "depth": 1,
                  "blob_file": "ddr_constant.bin", "buffer_types": ["constant"]}],
             "inputs": [{"name": "x", "memory_pool": "ddr_input", "offset": 0, "size": 2 * M * K,
                         "shape": [2 * M, K // 64, 64], "dtype": "int8"}],
             "outputs": [{"name": "o", "memory_pool": "ddr_output", "offset": 0, "size": M * N * 2,
                          "shape": [M, N // 64, 64], "dtype": "float16"}],
             "kernels": [{"name": name, "arguments": f.argument_memory_pool_names, "pipeline_stage": 0,
                          "source_file": f"{name}.c", "functions": {}}]}
    axm = out / "model.axm"
    with zipfile.ZipFile(axm, "w", zipfile.ZIP_STORED) as z:
        z.writestr("model.json", json.dumps(model, indent=1))
        z.write(out / f"{name}.c", f"{name}.c")
        z.write(out / f"{name}.elf", f"{name}.elf")
        z.writestr("ddr_constant.bin", const)
    return axm, len(tasks)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("K", type=int); ap.add_argument("N", type=int); ap.add_argument("M", type=int); ap.add_argument("out")
    a = ap.parse_args()
    W = np.random.default_rng(0).integers(-127, 128, (a.K, a.N), dtype=np.int8)
    print(build(W, a.M, a.out), plan(a.K, a.N, a.M))
