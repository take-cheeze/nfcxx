"""int8 conv on the NPU with the SAU dot-product instruction (llvm.shave.sau.dp4.v4i8.rr: 4 int8 MACs per call).

Activations: uint8 from onnxsim's QDQ scale, stored as xp = q - 128 (int8), packed 4 channels per i32 word, channel-last.
Weights: int8 (per output channel), packed the same way, laid out [o][kh][kw][c4].
Per output channel: s_o = sx * sw_o (float), b_o = (128 - zx) * sum_w_o * s_o + bias_o (float).
Kernel: acc = sum dp4(x_word, w_word) (i32); out = acc * s_o + b_o (f16).

Launch buffer (bytes): [x words (hp_t, wp, C4)] [w words (cblk, K, K, C4)] [params (cblk x (s, b) float32)] ; output f16.
"""
import os

SEED_LL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "gen", "relu_seed.ll")


def loop_acc(name, n, pre, pre_acc, body):
    """Loop with a carried i32 accumulator. body(iv, acc) -> (lines, new_acc). Returns (lines, result)."""
    out = [f"  br label %{name}_h", f"{name}_h:",
           f"  %{name}_iv = phi i32 [ 0, %{pre} ], [ %{name}_nx, %{name}_l ]",
           f"  %{name}_acc = phi i32 [ {pre_acc}, %{pre} ], [ %{name}_accn, %{name}_l ]",
           f"  %{name}_c = icmp slt i32 %{name}_iv, {n}",
           f"  br i1 %{name}_c, label %{name}_b, label %{name}_e",
           f"{name}_b:"]
    lines, new = body(f"%{name}_iv", f"%{name}_acc")
    out += lines
    out += [f"  %{name}_accn = add i32 {new}, 0",
            f"  br label %{name}_l", f"{name}_l:",
            f"  %{name}_nx = add i32 %{name}_iv, 1",
            f"  br label %{name}_h", f"{name}_e:",
            f"  %{name}_res = phi i32 [ %{name}_acc, %{name}_h ]"]
    return out, f"%{name}_res"


def loop(name, n, pre, body):
    out = [f"  br label %{name}_h", f"{name}_h:",
           f"  %{name}_iv = phi i32 [ 0, %{pre} ], [ %{name}_nx, %{name}_l ]",
           f"  %{name}_c = icmp slt i32 %{name}_iv, {n}",
           f"  br i1 %{name}_c, label %{name}_b, label %{name}_e",
           f"{name}_b:"]
    out += body(f"%{name}_iv", name)
    out += [f"  br label %{name}_l", f"{name}_l:",
            f"  %{name}_nx = add i32 %{name}_iv, 1",
            f"  br label %{name}_h", f"{name}_e:"]
    return out


def kernel_ll(C4, K, S, hp_t, wp, ho_t, wo, cblk, WB, PB, npad):
    head, rest = open(SEED_LL).read().split("  br label %34", 1)
    tail = rest[rest.index("45:"):].replace("45:", "exit:", 1)
    lines = ["  br label %P0", "P0:",
             "  %outh = bitcast i8* %12 to half*"]

    def c4_body(iv, acc):
        return [
            f"  %x1 = mul i32 %oh_iv, {S}",
            "  %x2 = add i32 %x1, %kh_iv",
            f"  %x3 = mul i32 %x2, {wp}",
            f"  %x4 = mul i32 %ow_iv, {S}",
            "  %x5 = add i32 %x3, %x4",
            "  %x6 = add i32 %x5, %kw_iv",
            f"  %x7 = mul i32 %x6, {C4 * 4}",
            f"  %x8 = mul i32 {iv}, 4",
            "  %xo = add i32 %x7, %x8",
            "  %xp = getelementptr i8, i8* %1, i32 %xo",
            "  %xpi = bitcast i8* %xp to i32*",
            "  %xw = load i32, i32* %xpi, align 4",
            f"  %q1 = mul i32 %o_iv, {K}",
            "  %q2 = add i32 %q1, %kh_iv",
            f"  %q3 = mul i32 %q2, {K}",
            "  %q4 = add i32 %q3, %kw_iv",
            f"  %q5 = mul i32 %q4, {C4 * 4}",
            f"  %q6 = mul i32 {iv}, 4",
            "  %q7 = add i32 %q5, %q6",
            f"  %wo = add i32 %q7, {WB}",
            "  %wp = getelementptr i8, i8* %1, i32 %wo",
            "  %wpi = bitcast i8* %wp to i32*",
            "  %ww = load i32, i32* %wpi, align 4",
            "  %xv = bitcast i32 %xw to <4 x i8>",
            "  %wv = bitcast i32 %ww to <4 x i8>",
            "  %d = call i32 @llvm.shave.sau.dp4.v4i8.rr(<4 x i8> %xv, <4 x i8> %wv)",
            f"  %an = add i32 {acc}, %d",
        ], "%an"

    def kw_body(iv, acc):
        return loop_acc("c4", C4, "kw_b", acc, c4_body)

    def kh_body(iv, acc):
        return loop_acc("kw", K, "kh_b", acc, kw_body)

    def o_body(iv, _):
        lines, res = loop_acc("kh", K, "o_b", "0", kh_body)
        out = list(lines)
        out += [
            f"  %sp = mul i32 %o_iv, 8",
            f"  %sp2 = add i32 %sp, {PB}",
            "  %spp = getelementptr i8, i8* %1, i32 %sp2",
            "  %spf = bitcast i8* %spp to float*",
            "  %sc = load float, float* %spf, align 4",
            "  %bp2 = add i32 %sp2, 4",
            "  %bpp = getelementptr i8, i8* %1, i32 %bp2",
            "  %bpf = bitcast i8* %bpp to float*",
            "  %bi = load float, float* %bpf, align 4",
            f"  %accf = sitofp i32 {res} to float",
            "  %mf = fmul float %accf, %sc",
            "  %yf = fadd float %mf, %bi",
            "  %yh = fptrunc float %yf to half",
            f"  %oa = mul i32 %oh_iv, {wo}",
            "  %ob1 = add i32 %oa, %ow_iv",
            f"  %ob2 = mul i32 %ob1, {cblk}",
            "  %ob3 = add i32 %ob2, %o_iv",
            "  %op = getelementptr half, half* %outh, i32 %ob3",
            "  store half %yh, half* %op, align 2",
        ]
        return out

    def ow_body(iv, _):
        return loop("o", cblk, "ow_b", o_body)

    def oh_body(iv, _):
        return loop("ow", wo, "oh_b", ow_body)

    lines += loop("oh", ho_t, "P0", oh_body)
    lines += ["  br label %exit"]
    decl = "declare i32 @llvm.shave.sau.dp4.v4i8.rr(<4 x i8>, <4 x i8>)"
    return (head + "\n".join(lines) + "\n\n" + tail).replace("\n\n\n!llvm.module.flags", "\n\n" + decl + "\n\n!llvm.module.flags", 1)
