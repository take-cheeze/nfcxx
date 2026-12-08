"""int8 conv kernel v2u (v2 unrolled): pointer-walking reduction, 4 output channels per pass, input word reused across the 4.

Same packing and parameters as conv_int8.py. Per output pixel and output-channel block of 4:
  for kh: for kw: for c4: x = load xword; for j in 0..3: a_j += dp4(x, w_j)
v2u: c4 loop unrolled by 4 when C4 % 4 == 0. Pointers advance by constants (no per-iteration index math). Loop-carried values are SSA phis.
"""
import os

SEED_LL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "gen", "relu_seed.ll")


def loopc(name, n, pre, carried, body):
    """Loop with loop-carried values. carried: list of (var, type, init). body(iv, cur) -> (lines, nxt) where cur
    maps var -> SSA name and nxt maps var -> SSA name of the next value (defined in the body's last block).
    Returns (lines, res) with res mapping var -> exit SSA name."""
    out = [f"  br label %{name}_h", f"{name}_h:",
           f"  %{name}_iv = phi i32 [ 0, %{pre} ], [ %{name}_nx, %{name}_l ]"]
    cur = {}
    for var, ty, init in carried:
        out.append(f"  %{name}_{var} = phi {ty} [ {init}, %{pre} ], [ %{name}_{var}_n, %{name}_l ]")
        cur[var] = f"%{name}_{var}"
    out += [f"  %{name}_c = icmp slt i32 %{name}_iv, {n}",
            f"  br i1 %{name}_c, label %{name}_b, label %{name}_e",
            f"{name}_b:"]
    lines, nxt = body(f"%{name}_iv", cur)
    out += lines
    for var, ty, _ in carried:
        src = nxt[var]
        if ty == "i32":
            out.append(f"  %{name}_{var}_n = add i32 {src}, 0")
        else:
            out.append(f"  %{name}_{var}_n = getelementptr i8, i8* {src}, i32 0")
    out += [f"  br label %{name}_l", f"{name}_l:",
            f"  %{name}_nx = add i32 %{name}_iv, 1",
            f"  br label %{name}_h", f"{name}_e:"]
    res = {}
    for var, ty, _ in carried:
        out.append(f"  %{name}_{var}_res = phi {ty} [ %{name}_{var}, %{name}_h ]")
        res[var] = f"%{name}_{var}_res"
    return out, res


def kernel_ll(C4, K, S, hp_t, wp, ho_t, wo, cblk, WB, PB, npad):
    assert cblk % 4 == 0
    head, rest = open(SEED_LL).read().split("  br label %34", 1)
    tail = rest[rest.index("45:"):].replace("45:", "exit:", 1)
    KKC = K * K * C4 * 4          # bytes per output channel of weights
    lines = ["  br label %P0", "P0:",
             "  %outh = bitcast i8* %12 to half*"]

    U = 4 if C4 % 4 == 0 else 1

    def c4_body(iv, cur):
        out = []
        nxt = {}
        accs = {"a%d" % j: cur["a%d" % j] for j in range(4)}
        for u in range(U):
            off_x = 4 * u
            out += [f"  %xc{u} = getelementptr i8, i8* {cur['xc']}, i32 {off_x}" if u else f"  %xc{u} = bitcast i8* {cur['xc']} to i8*",
                    f"  %xw_p{u} = bitcast i8* %xc{u} to i32*",
                    f"  %xw{u} = load i32, i32* %xw_p{u}, align 4",
                    f"  %xv{u} = bitcast i32 %xw{u} to <4 x i8>"]
            for j in range(4):
                out += [f"  %wo{u}_{j} = getelementptr i8, i8* {cur['wc']}, i32 {j * KKC + 4 * u}",
                        f"  %wp{u}_{j} = bitcast i8* %wo{u}_{j} to i32*",
                        f"  %ww{u}_{j} = load i32, i32* %wp{u}_{j}, align 4",
                        f"  %wv{u}_{j} = bitcast i32 %ww{u}_{j} to <4 x i8>",
                        f"  %dd{u}_{j} = call i32 @llvm.shave.sau.dp4.v4i8.rr(<4 x i8> %xv{u}, <4 x i8> %wv{u}_{j})",
                        f"  %an{u}_{j} = add i32 {accs['a%d' % j]}, %dd{u}_{j}"]
                accs["a%d" % j] = f"%an{u}_{j}"
        for j in range(4):
            nxt["a%d" % j] = accs["a%d" % j]
        out += [f"  %xc_n = getelementptr i8, i8* {cur['xc']}, i32 {4 * U}",
                f"  %wc_n = getelementptr i8, i8* {cur['wc']}, i32 {4 * U}"]
        nxt["xc"] = "%xc_n"
        nxt["wc"] = "%wc_n"
        return out, nxt

    def kw_body(iv, cur):
        carried = [("a0", "i32", cur["a0"]), ("a1", "i32", cur["a1"]), ("a2", "i32", cur["a2"]), ("a3", "i32", cur["a3"])]
        c4_lines, c4_res = loopc("c4", C4 // (4 if C4 % 4 == 0 else 1), "kw_b", [("xc", "i8*", cur["xk"]), ("wc", "i8*", cur["wk"])] + carried,
                                 c4_body)
        out = list(c4_lines)
        nxt = {"a%d" % j: c4_res["a%d" % j] for j in range(4)}
        out += [f"  %xk_n = getelementptr i8, i8* {cur['xk']}, i32 {C4 * 4}",
                f"  %wk_n = getelementptr i8, i8* {cur['wk']}, i32 {C4 * 4}"]
        nxt["xk"] = "%xk_n"
        nxt["wk"] = "%wk_n"
        return out, nxt

    def kh_body(iv, cur):
        carried = [("a0", "i32", cur["a0"]), ("a1", "i32", cur["a1"]), ("a2", "i32", cur["a2"]), ("a3", "i32", cur["a3"])]
        kw_lines, kw_res = loopc("kw", K, "kh_b", [("xk", "i8*", cur["xr"]), ("wk", "i8*", cur["wr"])] + carried,
                                 kw_body)
        out = list(kw_lines)
        nxt = {"a%d" % j: kw_res["a%d" % j] for j in range(4)}
        out += [f"  %xr_n = getelementptr i8, i8* {cur['xr']}, i32 {wp * C4 * 4}",
                f"  %wr_n = getelementptr i8, i8* {cur['wr']}, i32 {K * C4 * 4}"]
        nxt["xr"] = "%xr_n"
        nxt["wr"] = "%wr_n"
        return out, nxt

    def ob_body(iv, cur):
        # cur holds the pixel's base input pointer (xb) and this block's weight base (wb)
        out = [f"  %ob4 = mul i32 {iv}, 4",
               f"  %ob_w = mul i32 %ob4, {KKC}",
               f"  %ob_wb = getelementptr i8, i8* %1, i32 {WB}",
               "  %ob_wp = getelementptr i8, i8* %ob_wb, i32 0"]
        out += ["  %ob_wptr = getelementptr i8, i8* %ob_wp, i32 %ob_w"]
        carried = [("xr", "i8*", cur["xb"]), ("wr", "i8*", "%ob_wptr"),
                   ("a0", "i32", "0"), ("a1", "i32", "0"), ("a2", "i32", "0"), ("a3", "i32", "0")]
        kh_lines, kh_res = loopc("kh", K, "ob_b", carried, kh_body)
        out += kh_lines
        # epilogue: scale and offset per output channel, store f16
        for j in range(4):
            out += [f"  %pj{j}_4 = add i32 %ob4, {j}",
                    f"  %pj{j}_8 = mul i32 %pj{j}_4, 8",
                    f"  %pj{j}_b = getelementptr i8, i8* %1, i32 {PB}",
                    f"  %pj{j}_o = getelementptr i8, i8* %pj{j}_b, i32 %pj{j}_8",
                    f"  %pj{j}_sp = bitcast i8* %pj{j}_o to float*",
                    f"  %pj{j}_s = load float, float* %pj{j}_sp, align 4",
                    f"  %pj{j}_bp = getelementptr i8, i8* %pj{j}_o, i32 4",
                    f"  %pj{j}_bq = bitcast i8* %pj{j}_bp to float*",
                    f"  %pj{j}_bi = load float, float* %pj{j}_bq, align 4",
                    f"  %pj{j}_af = sitofp i32 {kh_res['a%d' % j]} to float",
                    f"  %pj{j}_m = fmul float %pj{j}_af, %pj{j}_s",
                    f"  %pj{j}_y = fadd float %pj{j}_m, %pj{j}_bi",
                    f"  %pj{j}_h = fptrunc float %pj{j}_y to half",
                    f"  %pj{j}_oi = add i32 {cur['opix']}, %pj{j}_4",
                    f"  %pj{j}_pp = getelementptr half, half* %outh, i32 %pj{j}_oi",
                    f"  store half %pj{j}_h, half* %pj{j}_pp, align 2"]
        return out, {}

    def ow_body(iv, cur):
        # input base for this output pixel: row oh*S, column ow*S (channel-last words)
        out = [f"  %xp1 = mul i32 {cur['oh']}, {S * wp * C4 * 4}",
               f"  %xp2 = mul i32 {iv}, {S * C4 * 4}",
               "  %xp3 = add i32 %xp1, %xp2",
               "  %xbase = getelementptr i8, i8* %1, i32 %xp3",
               f"  %opix0 = mul i32 {cur['oh']}, {wo}",
               f"  %opix1 = add i32 %opix0, {iv}",
               f"  %opix = mul i32 %opix1, {cblk}"]
        ob_lines = loop_ob(cur)
        return out + ob_lines, {}

    def loop_ob(cur):
        ob_cur = {"xb": "%xbase", "opix": "%opix"}
        lines, _ = loopc("ob", cblk // 4, "ow_b", [], lambda iv, c: ob_body(iv, {**ob_cur}))
        return lines

    def oh_body(iv, cur):
        lines, _ = loopc("ow", wo, "oh_b", [], lambda iv2, c: ow_body(iv2, {"oh": iv}))
        return lines, {}

    lines += loop_plain("oh", ho_t, "P0", oh_body)
    lines += ["  br label %exit"]
    decl = "declare i32 @llvm.shave.sau.dp4.v4i8.rr(<4 x i8>, <4 x i8>)"
    return (head + "\n".join(lines) + "\n\n" + tail).replace("\n\n\n!llvm.module.flags", "\n\n" + decl + "\n\n!llvm.module.flags", 1)


def loop_plain(name, n, pre, body):
    lines, _ = loopc(name, n, pre, [], body)
    return lines
