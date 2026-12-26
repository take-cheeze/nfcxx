# frozen_string_literal: true
# The 8-bit side of onnx_dsp_conv.rb: q8 maps (uint8 with a scale and a zero point) for the QuantizeLinear / DequantizeLinear form of a
# quantized model. The HMX's product and pipeline are onnx_dsp_conv.rb's; here are its weights and scale tables, and the HVX kernels.
#
# Results are the exact ones rounded to 8 bits: the HVX's to nearest, the HMX's within 1 (its scale has 11 bits; 97-99 % are the same).
module UopGen
  module OnnxDSPConv8
    CV = OnnxDSPConv

    # ***** the HMX's operands *****

    # An output channel's scale and what is added to its sum. m: the real multiplier; bias: less x's zero point times the weights; least,
    # most: what the products can sum to. nil: a multiplier the table cannot hold. An output that x moves by less than half a step (a
    # channel whose weights are nearly 0 has a tiny scale of its own) is a constant: no weights
    Column = Struct.new(:constant, :scale, :bias) do
      def self.of(m, bias, least, most, zy)
        if (most - least) * m < 0.5
          v = ((bias + (least + most) / 2.0) * m).round + zy
          return new(true, 0x3C00, v.clamp(0, 255) * 512 + 16) # (512 x 2^-9 = 1)
        end
        return nil unless m.between?(2.0**-22, 100.0)

        s = HMXQ4.f16_bits(512.0 * m)
        e = (s >> 10 & 31) - 15
        add = bias + (zy / m).round + (e <= 4 ? 1 << (4 - e) : 0) # (half of what the unit cuts off before it rounds)
        add.abs < 1 << 31 ? new(false, s, add) : nil
      end
    end

    # w: int8 [N, cg, taps] as an array, bias: integers, ms: multipliers -> a Column an output, or nil
    def self.columns(w, n, bias, ms, zx, zy)
      each = w.size / n
      cols = Array.new(n) do |j|
        part = w[j * each, each]
        above, sum = part.sum { |v| v.positive? ? v : 0 }, part.sum
        Column.of(ms[j], bias[j] - zx * sum, 255 * (sum - above), 255 * above, zy)
      end
      cols.all? ? cols : nil
    end

    # [output block][input block][tap] tiles of 1024 bytes: byte 128 (i / 4) + 4 o + i % 4 is input lane i of output lane o
    def self.pack_weights(w, n, cg, taps, group, cols, slide: false)
      from, span = CV.spans(cg * group, n, group)
      zero = "\0".b * 1024
      out = String.new(capacity: from.size * span * taps * 1024, encoding: Encoding::BINARY)
      from.each_with_index do |b0, nb|
        outs = (nb * 32...[nb * 32 + 32, n].min).reject { |j| cols[j].constant }.map { |j| [j, j / (n / group) * cg] }
        tiles = (b0...b0 + span).flat_map do |b|
          Array.new(taps) do |t|
            tile = nil
            outs.each do |j, c0|
              ([b * 32, c0].max...[b * 32 + 32, c0 + cg].min).each do |c|
                (tile ||= Array.new(1024, 0))[128 * (c % 32 / 4) + c % 4 + 4 * (j % 32)] = w[(j * cg + c - c0) * taps + t]
              end
            end
            tile ? tile.pack("c*") : zero
          end
        end
        out << CV.in_order(tiles, taps, slide)
      end
      out
    end

    # bit 22: round to nearest
    def self.pack_tables(cols)
      cols.each_slice(32).map do |s|
        (Array.new(32) { |i| s[i] ? 1 << 22 | s[i].scale : 0 } + Array.new(32) { |i| s[i] ? s[i].bias : 0 }).pack("l<*")
      end.join
    end

    # ***** HVX kernels *****

    # float32 -> 8 bits: x / scale to the nearest integer, within 0 .. 255. The mantissa of a sum with 1.5 * 2^15 is the quotient with 8
    # fraction bits, rounded as an integer: a qfloat sum loses a float's last bit (on a V68, a sum with 1.5 * 2^23 made a quarter off by 1)
    def self.to_words(scale, zero)
      f = ->(x) { [x].pack("e").unpack1("l<") }
      <<~C
        INL V words(V x) { /* the word 0 .. 255 of each float */
          x = Q6_Vsf_vmin_VsfVsf(Q6_Vsf_vmax_VsfVsf(x, Q6_V_vsplat_R(#{f.call(-zero * scale)})), Q6_V_vsplat_R(#{f.call((255 - zero) * scale)}));
          const V t = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vadd_Vqf32Vsf(Q6_Vqf32_vmpy_VsfVsf(x, Q6_V_vsplat_R(#{f.call(1.0 / scale)})), Q6_V_vsplat_R(0x47400000)));
          return Q6_Vw_vasr_VwVw(Q6_Vw_vsub_VwVw(t, Q6_V_vsplat_R(#{0x47400000 - (zero << 8) - 128})), Q6_V_vsplat_R(8));
        }
        /* four vectors of 32 floats, a pixel each */
        INL V bytes(const V* v) { return Q6_Vub_vpack_VhVh_sat(Q6_Vh_vpack_VwVw_sat(words(v[3]), words(v[2])), Q6_Vh_vpack_VwVw_sat(words(v[1]), words(v[0]))); }
      C
    end

    # float32 [N, C, H, W] -> q8; units of 32 pixels of a channel block
    def self.from_float(g, quant)
      units = g.cb * ((g.pixels + 31) / 32)
      CV.hvx("nx_to_q8_#{g}", { C: g.c, HW: g.h * g.w, PIXELS: g.pixels, P: g.p, RUNS: units / g.cb }, CV::TRANSPOSE + CV::GATHER + to_words(*quant),
             [g.bytes, g.c * g.pixels * 4], ["unsigned char", "float"], units, g.c * g.pixels, <<~'C')
               const int cb = u / RUNS, at = u % RUNS * 32, n = PIXELS - at < 32 ? PIXELS - at : 32, lanes = C - cb * 32 < 32 ? C - cb * 32 : 32;
               V v[32];
               gather(v, a1, cb, at, n, lanes);
               V* y = (V*)(a0 + ((size_t)cb * P + at) * 32);
               for (int i = 0; i < 8; i++) y[i] = bytes(v + 4 * i);
             C
    end

    # px16 -> q8
    def self.from_px(g, quant)
      px = CV::Geom.new(g.c, g.h, g.w, g.n)
      CV.hvx("nx_px_q8_#{g}", { P: g.p, PX16: px.p, RUNS: px.p / 32, PIXELS: g.pixels }, to_words(*quant), [g.bytes, px.bytes], ["unsigned char"] * 2, g.cb * px.p / 32, g.cb * px.p * 32, <<~'C')
        const V* x = (const V*)(a1 + ((size_t)(u / RUNS) * PX16 + u % RUNS * 32) * 64);
        V* y = (V*)(a0 + ((size_t)(u / RUNS) * P + u % RUNS * 32) * 32);
        const V one = Q6_Vh_vsplat_R(0x3C00);
        for (int i = 0; i < 8 && u % RUNS * 32 + 4 * i < PIXELS; i++) {
          V h[2];
          for (int k = 0; k < 2; k++) {
            const W2 w = Q6_Wqf32_vmpy_VhfVhf(x[2 * i + k], one);
            h[k] = Q6_Vh_vsat_VwVw(words(Q6_Vsf_equals_Vqf32(Q6_V_hi_W(w))), words(Q6_Vsf_equals_Vqf32(Q6_V_lo_W(w))));
          }
          y[i] = Q6_Vub_vpack_VhVh_sat(h[1], h[0]);
        }
      C
    end

    # q8 -> px16: v is fp16's 1024 + v with its bits or-ed in; (1024 + v) scale - (1024 + zero) scale in qf32
    def self.to_px(g, quant)
      px = CV::Geom.new(g.c, g.h, g.w, g.n)
      scale = HMXQ4.f16_bits(quant[0])
      CV.hvx("nx_q8_px_#{g}", { P: g.p, PX16: px.p, RUNS: px.p / 32, PIXELS: g.pixels }, "", [px.bytes, g.bytes], ["unsigned char"] * 2, g.cb * px.p / 32, g.cb * px.p * 32, <<~C)
        const V* x = (const V*)(a1 + ((size_t)(u / RUNS) * P + u % RUNS * 32) * 32);
        V* y = (V*)(a0 + ((size_t)(u / RUNS) * PX16 + u % RUNS * 32) * 64);
        const V base = Q6_Vh_vsplat_R(0x6400), scale = Q6_Vh_vsplat_R(#{scale}), less = Q6_V_vsplat_R(#{[-(1024 + quant[1]) * OnnxDSP.f16_value(scale)].pack("e").unpack1("l<")});
        for (int i = 0; i < 16 && u % RUNS * 32 + 2 * i < PIXELS; i++) {
          const W2 h = Q6_Wuh_vunpack_Vub(x[i / 2]), w = Q6_Wqf32_vmpy_VhfVhf(Q6_Vh_vadd_VhVh(i % 2 ? Q6_V_hi_W(h) : Q6_V_lo_W(h), base), scale);
          y[i] = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(Q6_Vqf32_vadd_Vqf32Vsf(Q6_V_hi_W(w), less), Q6_Vqf32_vadd_Vqf32Vsf(Q6_V_lo_W(w), less)));
        }
      C
    end

    # y = (a - za) sa / sy + (b - zb) sb / sy + zy within lo .. hi, in 16-bit fixed point
    def self.add(g, qa, qb, qy, lo, hi)
      ra, rb = qa[0] / qy[0], qb[0] / qy[0]
      shift = [15, Math.log2(32_767 / [ra, rb].max).floor].min
      raise CV::Error, "an 8-bit Add whose result has a scale #{[ra, rb].max.round} times finer than an operand's" if shift < 6

      one = 1 << shift
      add = ((qy[1] - ra * qa[1] - rb * qb[1]) * one).round + one / 2
      vectors = g.cb * g.p / 4
      CV.hvx("nx_q8_add_#{g}", { NV: vectors }, "", [g.bytes] * 3, ["unsigned char"] * 3, (vectors + 255) / 256, vectors * 64, <<~C)
        const int end = (u + 1) * 256 < NV ? (u + 1) * 256 : NV;
        const V ca = Q6_Vh_vsplat_R(#{(ra * one).round}), cb = Q6_Vh_vsplat_R(#{(rb * one).round}), k = Q6_V_vsplat_R(#{add}), lo = Q6_Vb_vsplat_R(#{lo}), hi = Q6_Vb_vsplat_R(#{hi});
        for (int i = u * 256; i < end; i++) {
          const W2 a = Q6_Wuh_vunpack_Vub(((const V*)a1)[i]), b = Q6_Wuh_vunpack_Vub(((const V*)a2)[i]);
          const W2 p = Q6_Ww_vmpyacc_WwVhVh(Q6_Ww_vmpy_VhVh(Q6_V_lo_W(a), ca), Q6_V_lo_W(b), cb), q = Q6_Ww_vmpyacc_WwVhVh(Q6_Ww_vmpy_VhVh(Q6_V_hi_W(a), ca), Q6_V_hi_W(b), cb);
          const V s = Q6_Vh_vasr_VwVwR_sat(Q6_Vw_vadd_VwVw(Q6_V_hi_W(p), k), Q6_Vw_vadd_VwVw(Q6_V_lo_W(p), k), #{shift});
          const V t = Q6_Vh_vasr_VwVwR_sat(Q6_Vw_vadd_VwVw(Q6_V_hi_W(q), k), Q6_Vw_vadd_VwVw(Q6_V_lo_W(q), k), #{shift});
          ((V*)a0)[i] = Q6_Vub_vmin_VubVub(Q6_Vub_vmax_VubVub(Q6_Vub_vpack_VhVh_sat(t, s), lo), hi);
        }
      C
    end

    def self.window(x, y, at, zx)
      { HI: x.h, WI: x.w, PI: x.p, IMAGES: x.n, HO: y.h, WO: y.w, PO: y.p, KH: at[:kh], KW: at[:kw], SH: at[:sh], SW: at[:sw], DH: at[:dh], DW: at[:dw],
        PT: at[:pt], PL: at[:pl], ZX: zx }
    end

    # the largest of a window's pixels; those outside are 0, the least. The rows' maximum first (rows: pixel -PL on), then along the row
    def self.max_pool(x, y, at)
      width = [(y.w + 3) * at[:sw] + (at[:kw] - 1) * at[:dw] + 4, at[:pl] + x.w + 4].max
      CV.hvx("nx_q8_max_#{x}", window(x, y, at, 0).merge(WIDTH: width), "", [y.bytes, x.bytes], ["unsigned char"] * 2, y.cb * y.n * y.h, y.cb * y.pixels * at[:kh] * at[:kw] * 16, <<~'C')
        const int cb = u / (IMAGES * HO), im = u / HO % IMAGES, oy = u % HO;
        const unsigned char* x = a1 + ((size_t)cb * PI + (size_t)im * HI * WI) * 32;
        { const int next = (oy + 1) * SH + (KH - 1) * DH - PT - SH + 1; if (oy + 1 < HO && next > 0 && next < HI) fetch(x + (size_t)next * WI * 32, WI * 32, SH); }
        V spill[(WIDTH + 3) / 4 + 1], *rows = (V*)g_scratch(core, sizeof spill);
        if (!rows) rows = spill;
        for (int i = 0; i < (WIDTH + 3) / 4 + 1; i++) rows[i] = Q6_V_vzero();
        unsigned char* row = (unsigned char*)rows;
        for (int dy = 0; dy < KH; dy++) {
          const int iy = oy * SH + dy * DH - PT;
          if (iy < 0 || iy >= HI) continue;
          const UV* r = (const UV*)(x + (size_t)iy * WI * 32);
          UV* to = (UV*)(row + PL * 32);
          for (int i = 0; i < WI / 4; i++) to[i] = Q6_Vub_vmax_VubVub(to[i], r[i]);
          if (WI % 4) to[WI / 4] = Q6_Vub_vmax_VubVub(to[WI / 4], Q6_V_vand_QR(Q6_Q_vsetq_R(WI % 4 * 32), -1) & r[WI / 4]);
        }
        unsigned char* y = a0 + ((size_t)cb * PO + ((size_t)im * HO + oy) * WO) * 32;
        for (int ox = 0; ox < WO; ox += 4) { /* m: a pixel's window beside its right neighbours', n: 4 pixels on, or t: a pixel a vector */
          const unsigned char* at = row + ox * SW * 32;
          V o;
          #define ALONG(at) ({ V m = *(const UV*)(at); for (int dx = 1; dx < KW; dx++) m = Q6_Vub_vmax_VubVub(m, *(const UV*)((at) + dx * DW * 32)); m; })
          if (SW == 1) o = ALONG(at);
          else if (SW == 2) { const V m = ALONG(at), n = ALONG(at + 128); o = Q6_V_lo_W(Q6_W_vdeal_VVR(n, m, -32)); }
          else o = quarters(ALONG(at), ALONG(at + SW * 32), ALONG(at + 2 * SW * 32), ALONG(at + 3 * SW * 32));
          if (ox + 3 < WO) *(UV*)(y + ox * 32) = o; else memcpy(y + ox * 32, &o, (WO - ox) * 32);
        }
      C
    end

    # a depthwise convolution: parameters out, x, weights, sums' constants. Four rows of the window side by side, a pixel a vector: a word is
    # a channel's four pixels of a column, times its four weights
    def self.depthwise(x, y, at, zx, zy, lo, hi)
      quads = (at[:kh] + 3) / 4
      sizes = [y.bytes, x.bytes, y.cb * quads * at[:kw] * 128, y.cb * 384]
      # pixels of a row that are read: from PL on the map's, the zero point before and after them
      width = [(y.w + 3) * at[:sw] + (at[:kw] - 1) * at[:dw] + 1, at[:pl] + x.w + 3].max
      CV.hvx("nx_q8_dw_#{x}_k#{at[:kh]}x#{at[:kw]}", window(x, y, at, zx).merge(QUADS: quads, WIDTH: width), "", sizes, ["unsigned char"] * 4, y.cb * y.n * y.h, y.cb * y.pixels * at[:kh] * at[:kw] * 16, <<~D)
        const int cb = u / (IMAGES * HO), im = u / HO % IMAGES, oy = u % HO;
        const unsigned char* x = a1 + ((size_t)cb * PI + (size_t)im * HI * WI) * 32;
        { const int next = (oy + 1) * SH + (KH - 1) * DH - PT; if (next > 0 && next < HI) fetch(x + (size_t)next * WI * 32, WI * 32, SH); }
        unsigned char* y = a0 + ((size_t)cb * PO + ((size_t)im * HO + oy) * WO) * 32;
        const V none = Q6_Vb_vsplat_R(ZX);
        V spill[QUADS][WIDTH], (*z)[WIDTH] = (V(*)[WIDTH])g_scratch(core, sizeof spill);
        if (!z) z = spill;
        for (int g = 0; g < QUADS; g++) {
          const UV* r[4]; int in[4];
          for (int k = 0; k < 4; k++) { const int iy = oy * SH + (4 * g + k) * DH - PT; in[k] = 4 * g + k < KH && iy >= 0 && iy < HI; r[k] = (const UV*)(x + (size_t)(in[k] ? iy : 0) * WI * 32); }
          for (int i = 0; i < PL; i++) z[g][i] = none;
          V* restrict to = z[g] + PL;
          #define FOUR(p, q, s, t) for (int i = 0; i < (WI + 3) / 4; i++) { \\
            const W2 a = Q6_W_vshuff_VVR(q, p, -1), b = Q6_W_vshuff_VVR(t, s, -1); \\
            const W2 c = Q6_W_vshuff_VVR(Q6_V_lo_W(b), Q6_V_lo_W(a), -2), d = Q6_W_vshuff_VVR(Q6_V_hi_W(b), Q6_V_hi_W(a), -2); \\
            to[4 * i] = Q6_V_lo_W(c); to[4 * i + 1] = Q6_V_hi_W(c); to[4 * i + 2] = Q6_V_lo_W(d); to[4 * i + 3] = Q6_V_hi_W(d); }
          /* the cases of most rows without a branch a pixel */
          const UV *r0 = r[0], *r1 = r[1], *r2 = r[2], *r3 = r[3];
          if (in[0] && in[1] && in[2] && in[3]) FOUR(r0[i], r1[i], r2[i], r3[i])
          else if (in[0] && in[1] && in[2]) FOUR(r0[i], r1[i], r2[i], none)
          else if (in[0] && !in[1]) FOUR(r0[i], none, none, none)
          else FOUR((in[0] ? r0[i] : none), (in[1] ? r1[i] : none), (in[2] ? r2[i] : none), (in[3] ? r3[i] : none))
          for (int i = PL + WI; i < WIDTH; i++) z[g][i] = none;
        }
        const V *w = (const V*)a2 + cb * QUADS * KW, *k = (const V*)a3 + cb * 3;
        const V zy = Q6_Vh_vsplat_R(#{zy}), lo = Q6_Vb_vsplat_R(#{lo}), hi = Q6_Vb_vsplat_R(#{hi});
        const V left = Q6_V_vand_VV(k[1], Q6_V_vsplat_R(255)), right = Q6_Vw_vasr_VwVw(k[1], Q6_V_vsplat_R(8)), m = k[2];
        const V half = Q6_Vw_vasl_VwVw(Q6_V_vsplat_R(1), Q6_Vw_vsub_VwVw(right, Q6_V_vsplat_R(1)));
        for (int ox = 0; ox < WO; ox += 4) {
          V p = k[0], q = p, r = p, s = p;
          #pragma clang loop unroll(full)
          for (int g = 0; g < QUADS; g++)
            #pragma clang loop unroll(full)
            for (int dx = 0; dx < KW; dx++) {
              const V *v = z[g] + ox * SW + dx * DW, c = w[g * KW + dx];
              p = Q6_Vw_vrmpyacc_VwVubVb(p, v[0], c); q = Q6_Vw_vrmpyacc_VwVubVb(q, v[SW], c);
              r = Q6_Vw_vrmpyacc_VwVubVb(r, v[2 * SW], c); s = Q6_Vw_vrmpyacc_VwVubVb(s, v[3 * SW], c);
            }
          /* a * m / 2^31, rounded, then the rounding shift that is left */
          #define SCALE(a) do { a = Q6_Vw_vasl_VwVw(a, left); a = Q6_Vw_vmpyoacc_VwVwVh_s1_rnd_sat_shift(Q6_Vw_vmpye_VwVuh(a, m), a, m); a = Q6_Vw_vasr_VwVw(Q6_Vw_vadd_VwVw(a, half), right); } while (0)
          SCALE(p); SCALE(q); SCALE(r); SCALE(s);
          const V e = Q6_Vh_vadd_VhVh(Q6_Vh_vpack_VwVw_sat(q, p), zy), f = Q6_Vh_vadd_VhVh(Q6_Vh_vpack_VwVw_sat(s, r), zy);
          const V o = Q6_Vub_vmin_VubVub(Q6_Vub_vmax_VubVub(Q6_Vub_vpack_VhVh_sat(f, e), lo), hi);
          if (ox + 3 < WO) *(UV*)(y + ox * 32) = o; else memcpy(y + ox * 32, &o, (WO - ox) * 32);
        }
      D
    end

    # w: int8 [C, taps] -> its weights and, for a block of 32 channels, three vectors: the bias, the shifts left | right << 8, the 31-bit multiplier
    def self.pack_depthwise(w, c, kh, kw, bias, ms, zx)
      taps = kh * kw
      weights = (0...c).step(32).flat_map do |c0|
        (0...(kh + 3) / 4).to_a.product((0...kw).to_a).flat_map do |g, dx|
          (0...32).flat_map { |i| (0...4).map { |t| c0 + i < c && g * 4 + t < kh ? w[(c0 + i) * taps + (g * 4 + t) * kw + dx] : 0 } }
        end
      end
      each = Array.new((c + 31) / 32 * 32) do |j|
        next [0, 1 << 8, 0] if j >= c

        part = w[j * taps, taps]
        b = bias[j] - zx * part.sum
        left = 30 - [255 * part.sum(&:abs) + b.abs, 1].max.bit_length
        raise CV::Error, "a depthwise sum past 30 bits" if left.negative?

        mant, e = Math.frexp(ms[j]) # the multiplier is mant 2^e, 1/2 <= mant < 1
        right = left - e
        next [0, 1 << 8, 0] if right > 31 # (less than half a step)
        left, right = left + 1 - right, 1 if right < 1
        raise CV::Error, "a depthwise multiplier of #{ms[j]}" if left.negative?

        [b, left | right << 8, [(mant * (1 << 31)).round, (1 << 31) - 1].min]
      end
      [weights.pack("c*"), each.each_slice(32).flat_map { |s| s.transpose.flatten }.pack("l<*")]
    end
  end
end
