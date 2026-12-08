"""int8 conv kernel v4: two horizontally adjacent output pixels x four output channels per pass.

Per (kh, kw, c4) step: 2 input-word loads (one per pixel), 4 weight-word loads (one per channel), 8 dp4 calls,
8 adds. Each weight load is shared by the two pixels and each input load by the four channels.
Requires wo even and cblk % 4 == 0. Same packing and parameters as conv_int8_v2.py.
"""
import os

SEED_LL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "gen", "relu_seed.ll")


def loopc(name, n, pre, carried, body):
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
    assert cblk % 4 == 0 and wo % 2 == 0
    head, rest = open(SEED_LL).read().split("  br label %34", 1)
    tail = rest[rest.index("45:"):].replace("45:", "exit:", 1)
    KKC = K * K * C4 * 4
    SC4 = S * C4 * 4          # byte step between the two output pixels' input words
    accs = [f"a{p}{j}" for p in range(2) for j in range(4)]
    lines = ["  br label %P0", "P0:", "  %outh = bitcast i8* %12 to half*"]

    def c4_body(iv, cur):
        out = [f"  %xp_0 = bitcast i8* {cur['xc']} to i32*",
               "  %xw0 = load i32, i32* %xp_0, align 4",
               "  %xv0 = bitcast i32 %xw0 to <4 x i8>",
               f"  %xc1 = getelementptr i8, i8* {cur['xc']}, i32 {SC4}",
               "  %xp_1 = bitcast i8* %xc1 to i32*",
               "  %xw1 = load i32, i32* %xp_1, align 4",
               "  %xv1 = bitcast i32 %xw1 to <4 x i8>"]
        nxt = {}
        for j in range(4):
            out += [f"  %wo{j} = getelementptr i8, i8* {cur['wc']}, i32 {j * KKC}",
                    f"  %wp{j} = bitcast i8* %wo{j} to i32*",
                    f"  %ww{j} = load i32, i32* %wp{j}, align 4",
                    f"  %wv{j} = bitcast i32 %ww{j} to <4 x i8>"]
            for p in range(2):
                out += [f"  %d{p}{j} = call i32 @llvm.shave.sau.dp4.v4i8.rr(<4 x i8> %xv{p}, <4 x i8> %wv{j})",
                        f"  %an{p}{j} = add i32 {cur['a%d%d' % (p, j)]}, %d{p}{j}"]
                nxt["a%d%d" % (p, j)] = f"%an{p}{j}"
        out += [f"  %xc_n = getelementptr i8, i8* {cur['xc']}, i32 4",
                f"  %wc_n = getelementptr i8, i8* {cur['wc']}, i32 4"]
        nxt["xc"] = "%xc_n"
        nxt["wc"] = "%wc_n"
        return out, nxt

    def acc_carried(cur):
        return [(a, "i32", cur[a]) for a in accs]

    def kw_body(iv, cur):
        c4_lines, c4_res = loopc("c4", C4, "kw_b", [("xc", "i8*", cur["xk"]), ("wc", "i8*", cur["wk"])] + acc_carried(cur),
                                 c4_body)
        out = list(c4_lines)
        nxt = {a: c4_res[a] for a in accs}
        out += [f"  %xk_n = getelementptr i8, i8* {cur['xk']}, i32 {C4 * 4}",
                f"  %wk_n = getelementptr i8, i8* {cur['wk']}, i32 {C4 * 4}"]
        nxt["xk"] = "%xk_n"
        nxt["wk"] = "%wk_n"
        return out, nxt

    def kh_body(iv, cur):
        kw_lines, kw_res = loopc("kw", K, "kh_b", [("xk", "i8*", cur["xr"]), ("wk", "i8*", cur["wr"])] + acc_carried(cur),
                                 kw_body)
        out = list(kw_lines)
        nxt = {a: kw_res[a] for a in accs}
        out += [f"  %xr_n = getelementptr i8, i8* {cur['xr']}, i32 {wp * C4 * 4}",
                f"  %wr_n = getelementptr i8, i8* {cur['wr']}, i32 {K * C4 * 4}"]
        nxt["xr"] = "%xr_n"
        nxt["wr"] = "%wr_n"
        return out, nxt

    def ob_body(iv, cur):
        out = [f"  %ob4 = mul i32 {iv}, 4",
               f"  %ob_w = mul i32 %ob4, {KKC}",
               f"  %ob_wb = getelementptr i8, i8* %1, i32 {WB}",
               "  %ob_wptr = getelementptr i8, i8* %ob_wb, i32 %ob_w"]
        carried = [("xr", "i8*", cur["xb"]), ("wr", "i8*", "%ob_wptr")] + [(a, "i32", "0") for a in accs]
        kh_lines, kh_res = loopc("kh", K, "ob_b", carried, kh_body)
        out += kh_lines
        for p in range(2):
            for j in range(4):
                tag = f"q{p}{j}"
                out += [f"  %{tag}_4 = add i32 %ob4, {j}",
                        f"  %{tag}_8 = mul i32 %{tag}_4, 8",
                        f"  %{tag}_b = getelementptr i8, i8* %1, i32 {PB}",
                        f"  %{tag}_o = getelementptr i8, i8* %{tag}_b, i32 %{tag}_8",
                        f"  %{tag}_sp = bitcast i8* %{tag}_o to float*",
                        f"  %{tag}_s = load float, float* %{tag}_sp, align 4",
                        f"  %{tag}_bp = getelementptr i8, i8* %{tag}_o, i32 4",
                        f"  %{tag}_bq = bitcast i8* %{tag}_bp to float*",
                        f"  %{tag}_bi = load float, float* %{tag}_bq, align 4",
                        f"  %{tag}_af = sitofp i32 {kh_res['a%d%d' % (p, j)]} to float",
                        f"  %{tag}_m = fmul float %{tag}_af, %{tag}_s",
                        f"  %{tag}_y = fadd float %{tag}_m, %{tag}_bi",
                        f"  %{tag}_h = fptrunc float %{tag}_y to half",
                        f"  %{tag}_oi = add i32 {cur['opix%d' % p]}, %{tag}_4",
                        f"  %{tag}_pp = getelementptr half, half* %outh, i32 %{tag}_oi",
                        f"  store half %{tag}_h, half* %{tag}_pp, align 2"]
        return out, {}

    def ow_body(iv, cur):
        # iv: pair index; output pixels 2*iv and 2*iv+1 on row cur['oh']
        out = [f"  %pxa = mul i32 {cur['oh']}, {S * wp * C4 * 4}",
               f"  %pxb = mul i32 {iv}, {2 * S * C4 * 4}",
               "  %pxc = add i32 %pxa, %pxb",
               "  %xbase = getelementptr i8, i8* %1, i32 %pxc",
               f"  %orow = mul i32 {cur['oh']}, {wo}",
               f"  %ocol = mul i32 {iv}, 2",
               "  %opos = add i32 %orow, %ocol",
               f"  %opix0 = mul i32 %opos, {cblk}",
               f"  %opix1 = add i32 %opix0, {cblk}"]
        ob_lines, _ = loopc("ob", cblk // 4, "ow_b", [], lambda ivv, c: ob_body(ivv, {"xb": "%xbase", "opix0": "%opix0", "opix1": "%opix1"}))
        return out + ob_lines, {}

    def oh_body(iv, cur):
        lines, _ = loopc("ow", wo // 2, "oh_b", [], lambda ivv, c: ow_body(ivv, {"oh": iv}))
        return lines, {}

    lines += loopc("oh", ho_t, "P0", [], oh_body)[0]
    lines += ["  br label %exit"]
    decl = "declare i32 @llvm.shave.sau.dp4.v4i8.rr(<4 x i8>, <4 x i8>)"
    return (head + "\n".join(lines) + "\n\n" + tail).replace("\n\n\n!llvm.module.flags", "\n\n" + decl + "\n\n!llvm.module.flags", 1)
