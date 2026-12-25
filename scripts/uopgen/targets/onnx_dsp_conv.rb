# frozen_string_literal: true
# Convolutions for onnx_dsp.rb: Conv (and Gemm, a 1x1 one) as an fp16 matrix product on the HMX, and the HVX kernels around it.
#
# Feature maps [N, C, H, W] between these ops are "px16": fp16 [C / 32][pixels][32], a pixel's 32 channels side by side, pixels in raster
# order and image after image, each plane padded to a multiple of 32 pixels (the padding holds anything) and the region by 128 bytes that a vector load may
# reach into. A vector is two pixels; an HMX tile is 32 pixels x 32 channels with the rows of two pixels interleaved, one shuffle away.
#
# The product: a row of activation tiles is 32 output pixels, and its columns are the input's channel blocks x the kernel's taps. An
# output block of a grouped convolution reads the columns of the input blocks its groups span.
# "q8" maps are the same in uint8 (onnx_dsp_conv8.rb): [C / 32][pixels][32], planes of a multiple of 64 pixels. A vector is four pixels, and
# 64 pixels of a channel block are an HMX tile as they are; its product with int8 weights is three times as fast as fp16's.
#
# The product is done in steps (a block of tile rows with a group of output blocks), in a pipeline: while the graph thread runs step s on the
# HMX, the pool's other threads bring the operands of step s + 1 into VTCM and write out the results of step s - 1.
require "digest"
require_relative "onnx_dsp_ops"

module UopGen
  module OnnxDSPConv
    class Error < StandardError; end

    OPS = OnnxDSPOps
    VTCM_KB = 4096 # for the kernels' operands
    TILE = 2048
    TABLES = 8 # tiles for the bias tables
    PAGE = 256 * 1024 # an HMX read must not cross a page of VTCM's mapping, a multiple of this (hexagon_convnext.rb)

    # n images of c channels, h x w pixels, q: in uint8; cb channel blocks, p pixels a plane, tile: pixels an HMX tile
    Geom = Struct.new(:c, :h, :w, :n, :q) do
      def tile = q ? 64 : 32
      def cb = (c + 31) / 32
      def pixels = n * h * w
      def p = (pixels + tile - 1) / tile * tile
      def to_s = "#{"#{n}x" if n > 1}#{c}x#{h}x#{w}"
      def bytes = cb * p * (q ? 32 : 64) + 128
    end

    # [N, C, H, W], or channels last: [N, C], a transformer's [N, tokens, C]: a pixel each
    def self.geom(dims, q = false)
      raise Error, "a feature map of a number" if dims.empty?
      return Geom.new(dims.last, 1, 1, dims[0..-2].reduce(1, :*), q) unless dims.size == 4

      Geom.new(dims[1], dims[2], dims[3], dims[0], q)
    end

    # mt tile rows of ka columns, nt output blocks that read kt of them each; rows: tile rows a step, cols: output blocks a step
    Plan = Struct.new(:mt, :kt, :nt, :ka, :rows, :cols, :q) do
      def blocks = (mt + rows - 1) / rows
      def groups = (nt + cols - 1) / cols
      def steps = blocks * groups
      def slots(n) = n > 1 ? 2 : 1
      def weights = (kt * cols * slots(groups) + (q ? 1 : 0)) / (q ? 2 : 1) # (an int8 weight tile is half a tile)
      def tiles = ka * rows * slots(blocks) + weights + 2 * rows * cols
      def copied = kt * nt * (groups > 1 ? blocks : 1)
      # microseconds, roughly: the products, a pipeline's start and end, a step's barriers, weights from DDR
      def cost = mt * kt * nt * (q ? 0.008 : 0.012) * (1 + 2.0 / steps) + 5 * steps + copied * (q ? 0.1 : 0.2)
    end

    def self.plan(mt, kt, nt, ka: kt, q: nil, tiles: VTCM_KB * 1024 / TILE - TABLES)
      best = nil
      (1..[nt, TABLES * TILE / 512].min).each do |cols| # (two tables of 256 bytes an output block)
        (1..mt).each do |rows|
          p = Plan.new(mt, kt, nt, ka, rows, cols, q)
          break if ka * rows + kt * cols / (q ? 2 : 1) + 2 * rows * cols > tiles

          best = p if p.tiles <= tiles && (best.nil? || p.cost < best.cost)
        end
      end
      best or raise Error, "a kernel of #{ka} x 32 inputs does not fit VTCM"
    end

    TYPES = <<~'C'
      #include <stdint.h>
      #include <string.h>
      #include <hexagon_types.h>
      #include <hexagon_protos.h>
      #include <hvx_hexagon_protos.h>
      typedef HVX_Vector V;
      typedef HVX_VectorPair W2;
      typedef HVX_Vector __attribute__((aligned(2))) UV;
      #define INL static inline __attribute__((always_inline))
      INL V add_hf(V a, V b) { return Q6_Vhf_equals_Vqf16(Q6_Vqf16_vadd_VhfVhf(a, b)); }
      INL V low_half(void) { return Q6_V_vand_QR(Q6_Q_vsetq_R(64), -1); }
      /* a's first 64 bytes, then b's first 64 bytes */
      INL V halves(V a, V b) { return Q6_V_vmux_QVV(Q6_Q_vsetq_R(64), a, Q6_V_vror_VR(b, 64)); }
      /* four vectors' first 32 bytes */
      INL V quarters(V a, V b, V c, V d) { const HVX_VectorPred q = Q6_Q_vsetq_R(32); return halves(Q6_V_vmux_QVV(q, a, Q6_V_vror_VR(b, 96)), Q6_V_vmux_QVV(q, c, Q6_V_vror_VR(d, 96))); }
      INL void fetch(const void* p, unsigned width, unsigned rows) { __asm__ volatile("l2fetch(%0, %1)" ::"r"(p), "r"(((unsigned long long)width << 32) | ((unsigned long long)width << 16) | rows)); }
    C

    HMX = <<~'C'
      extern unsigned char* __hmx_vtcm;
      int g_pool_size(void);
      void g_pool_run(void (*f)(unsigned char**, int), unsigned char** R, int n, void (*h)(unsigned char**), unsigned char** hR);
      static unsigned char* vt;
      static const unsigned char *in_, *wt_, *bias_, *add_;
      static unsigned char* out_;
      static int phase, nprep_a, nprep_w, nunits, next_unit;
      #define MIN(a, b) ((a) < (b) ? (a) : (b))
      INL int rows_of(int s) { return MIN(ROWS, MT - s / GROUPS * ROWS); }
      INL int cols_of(int s) { return MIN(COLS, NT - s % GROUPS * COLS); }
      INL unsigned char* slot_a(int s) { return vt + A_AT + (size_t)(BLOCKS > 1 ? s / GROUPS & 1 : 0) * ROWS * KA * 2048; }
      INL unsigned char* slot_w(int s) { return vt + W_AT + (size_t)(GROUPS > 1 ? s & 1 : 0) * COLS * KT * WT; }
      INL unsigned char* slot_b(int s) { return vt + (GROUPS > 1 ? s & 1 : 0) * COLS * 256; }
      INL unsigned char* slot_o(int s) { return vt + O_AT + (size_t)(s & 1) * ROWS * COLS * 2048; }

      /* pixels at[0 ..] of a channel block, -1: outside the map */
      #if Q8
      INL V pixels(const unsigned char* x, const int* at) {
        const int p = at[0], step = at[1] - p;
        if (p >= 0 && (step == 1 || step == 2) && at[2] == p + 2 * step && at[3] == p + 3 * step)
          return step == 1 ? *(const UV*)(x + p * 32) : Q6_V_lo_W(Q6_W_vdeal_VVR(*(const UV*)(x + p * 32 + 128), *(const UV*)(x + p * 32), -32));
        V v[4];
        for (int i = 0; i < 4; i++) v[i] = at[i] < 0 ? Q6_Vb_vsplat_R(ZX) : *(const UV*)(x + at[i] * 32);
        return quarters(v[0], v[1], v[2], v[3]);
      }
      #else
      INL V pixels(const unsigned char* x, const int* at) {
        const int p = at[0], q = at[1];
        if (p >= 0 && q == p + 1) return Q6_Vh_vshuff_Vh(*(const UV*)(x + p * 64));
        const V u = p < 0 ? Q6_V_vzero() : *(const UV*)(x + p * 64), v = q < 0 ? Q6_V_vzero() : *(const UV*)(x + q * 64);
        return Q6_V_lo_W(Q6_W_vshuff_VVR(v, u, -2));
      }
      #endif
      /* tile row t of the map, the taps of kernel row dy: into tile row r of the slot */
      static void prep_a(unsigned char* a, int r, int t, int dy) {
        const int first = t * PX;
        for (int dx = 0; dx < KW; dx++) {
          int at[PX];
          for (int i = 0, m, im = first / (HO * WO), oy = first / WO % HO, ox = first % WO; i < PX; i += m) { /* a run of an output row */
            const int y = oy * SH + dy * DH - PT, x = ox * SW + dx * DW - PL, in = im < IMAGES && y >= 0 && y < HI, row = (im * HI + y) * WI;
            m = MIN(WO - ox, PX - i);
            for (int j = 0; j < m; j++) at[i + j] = in && (unsigned)(x + j * SW) < WI ? row + x + j * SW : -1;
            ox = 0;
            if (++oy == HO) oy = 0, im++;
          }
          for (int c = 0; c < CB; c++) {
            const unsigned char* x = in_ + (size_t)c * PI * (2048 / PX);
            V* o = (V*)(a + ((size_t)r * KA + c * KH * KW + dy * KW + dx) * 2048);
            for (int i = 0; i < 16; i++) o[i] = pixels(x, at + i * (PX / 16));
          }
        }
      }
      /* output block n's weights and biases */
      static void prep_w(unsigned char* w, unsigned char* b, int n) {
        #if WMAP  /* a map of KT * 32 pixels of the outputs' channels: a tile of it is a weight tile. Past its WROWS pixels: 0 */
        for (int k = 0; k < KT * 16; k++) {
          V v = *(const V*)(wt_ + ((size_t)n * KT * 32 + 2 * k) * 64);
          if (2 * k + 1 >= WROWS) v = 2 * k >= WROWS ? Q6_V_vzero() : Q6_V_vand_VV(v, low_half());
          ((V*)w)[k] = Q6_Vh_vshuff_Vh(v);
        }
        *(V*)b = *(V*)(b + 128) = Q6_V_vzero(); (void)bias_;
        #else
        const unsigned char* from = wt_ + (size_t)n * KT * WT;
        for (int k = 0; k < KT; k++) {
          if (k + 2 < KT) fetch(from + (k + 2) * WT, 128, WT / 128);
          const V* a = (const V*)(from + k * WT); V* o = (V*)(w + k * WT);
          for (int i = 0; i < WT / 128; i += 4) { const V p = a[i], q = a[i + 1], r = a[i + 2], s = a[i + 3]; o[i] = p; o[i + 1] = q; o[i + 2] = r; o[i + 3] = s; }
        }
        *(V*)b = *(const V*)(bias_ + n * 256); *(V*)(b + 128) = *(const V*)(bias_ + n * 256 + 128);
        #endif
      }
      static void unpack(int s, int n) {
        const int t0 = s / GROUPS * ROWS, nb = s % GROUPS * COLS + n;
        const size_t at = ((size_t)nb * PO + t0 * PX) * (2048 / PX);
        const V* a = (const V*)(slot_o(s) + (size_t)n * ROWS * 2048);
        V* y = (V*)(out_ + at);
        #if ADD
        const V* e = (const V*)(add_ + at);
        #endif
        #if Q8
        const V least = Q6_Vb_vsplat_R(LO), most = Q6_Vb_vsplat_R(HI8);
        for (int i = 0; i < rows_of(s) * 16; i++) y[i] = LO > 0 || HI8 < 255 ? Q6_Vub_vmin_VubVub(Q6_Vub_vmax_VubVub(a[i], least), most) : a[i];
        #else
        const V zero = Q6_V_vzero(), top = Q6_Vh_vsplat_R(TOP);
        for (int i = 0; i < rows_of(s) * 16; i++) {
          V v = Q6_Vh_vdeal_Vh(a[i]);
          #if ADD
          v = add_hf(v, e[i]);
          #endif
          #if RELU  /* fp16 bits order as 16-bit integers from 0 up, and every negative is below 0 */
          v = Q6_Vh_vmin_VhVh(Q6_Vh_vmax_VhVh(v, zero), top);
          #endif
          y[i] = v;
        }
        (void)zero; (void)top;
        #endif
      }
      static void unit(int u) {
        const int s = phase;
        if (u < nprep_a) { prep_a(slot_a(s), u / KH, s / GROUPS * ROWS + u / KH, u % KH); return; }
        u -= nprep_a;
        if (u < nprep_w) { prep_w(slot_w(s) + (size_t)u * KT * WT, slot_b(s) + u * 256, s % GROUPS * COLS + u); return; }
        unpack(s - 2, u - nprep_w);
      }
      static void work(void) { for (int u; (u = __atomic_fetch_add(&next_unit, 1, __ATOMIC_RELAXED)) < nunits;) unit(u); }
      static void helper(unsigned char** R, int slice) { (void)R; (void)slice; work(); __asm__ volatile("barrier" ::: "memory"); }
      /* the accumulators += n activation tiles x n weight tiles, up to 32 a read, none across a page of VTCM */
      INL void multiply(const unsigned char* a, const unsigned char* w, int n) {
        for (int k = 0, m; k < n; k += m) {
          const int pa = (int)((PAGE - ((uintptr_t)(a + k * 2048) & (PAGE - 1))) >> 11), pw = (int)((PAGE - ((uintptr_t)(w + k * WT) & (PAGE - 1))) / WT);
          m = MIN(MIN(n - k, 32), MIN(pa, pw));
          const int l = m * 2048 - 1;
          #if Q8
          __asm__ volatile("{ activation.ub = mxmem(%0,%1):deep:cm\n weight.b = mxmem(%2,%3) }" ::"r"(a + k * 2048), "r"(l), "r"(w + k * WT), "r"(m * WT - 1) : "memory");
          #else
          __asm__ volatile("{ activation.hf = mxmem(%0,%1):deep\n weight.hf = mxmem(%2,%3) }" ::"r"(a + k * 2048), "r"(l), "r"(w + k * 2048), "r"(l) : "memory");
          #endif
        }
      }
      static void matrix(unsigned char** R) {
        (void)R;
        const int s = phase - 1;
        if (s >= 0 && s < BLOCKS * GROUPS)
          for (int n = 0; n < cols_of(s); n++) {
            #if Q8  /* word i: output i's scale, word 32 + i: what is added to its sum */
            __asm__ volatile("bias = mxmem2(%0)" ::"r"(slot_b(s) + n * 256) : "memory");
            #else
            __asm__ volatile("bias = mxmem(%0)" ::"r"(slot_b(s) + n * 256) : "memory");
            #endif
            for (int t = 0; t < rows_of(s); t++) {
              multiply(slot_a(s) + ((size_t)t * KA + FIRST(s % GROUPS * COLS + n)) * 2048, slot_w(s) + (size_t)n * KT * WT, KT);
              #if Q8
              __asm__ volatile("mxmem(%0,%1):after:cm:sat.ub = acc" ::"r"(slot_o(s) + ((size_t)n * ROWS + t) * 2048), "r"(0) : "memory");
              #else
              __asm__ volatile("mxmem(%0,%1):after.hf = acc" ::"r"(slot_o(s) + ((size_t)n * ROWS + t) * 2048), "r"(0) : "memory");
              #endif
            }
          }
        __asm__ volatile("barrier" ::: "memory");
        work();
      }
      static void run(void) {
        vt = __hmx_vtcm;
        for (phase = 0; phase < BLOCKS * GROUPS + 2; phase++) {
          const int s = phase, live = s < BLOCKS * GROUPS;
          nprep_a = live && s % GROUPS == 0 ? rows_of(s) * KH : 0;
          nprep_w = live && (GROUPS > 1 || s == 0) ? cols_of(s) : 0;
          nunits = nprep_a + nprep_w + (s >= 2 ? cols_of(s - 2) : 0);
          next_unit = 0;
          __asm__ volatile("barrier" ::: "memory");
          g_pool_run(helper, 0, g_pool_size() > 1 ? g_pool_size() - 1 : 1, matrix, 0);
        }
      }
    C

    def self.finish(base, src, sig, body, threads)
      core = "#{src}\n__attribute__((noinline)) void KNAME(#{sig.join(", ")}#{", const int core" if threads.positive?}) {\n#{body}}\n"
      name = "#{base}_#{Digest::SHA256.hexdigest(core)[0, 8]}"
      [name, core.sub("KNAME", name), threads]
    end

    def self.param(type, bytes, j) = "#{type}* restrict __attribute__((align_value(#{type == "float" ? 4 : 128}))) data#{j}_#{bytes / { "float" => 4, "unsigned char" => 1 }.fetch(type)}"

    # out = conv(x) [+ add] [clamped to 0 .. top]: parameters out, x, weights, biases [, add]. at: kh kw sh sw dh dw pt pl; top: nil, or
    # the upper bound's fp16 bits. q8 maps: zx, the zero point of x, and the range lo .. hi of the results
    # weights: the map (y's channels, x's channels as its pixels) that is multiplied, instead of constants: a product of two matrices, no biases
    def self.conv(x, y, at, group: 1, add: false, top: nil, zx: 0, lo: 0, hi: 255, weights: nil)
      taps = at[:kh] * at[:kw]
      from, span = spans(x.c, y.c, group)
      pl = plan(y.p / y.tile, taps * span, y.cb, ka: taps * x.cb, q: x.q)
      wt = x.q ? 1024 : TILE
      a, w = TABLES * TILE, pl.ka * pl.rows * pl.slots(pl.blocks) * TILE
      defs = { CB: x.cb, HI: x.h, WI: x.w, PI: x.p, NT: y.cb, HO: y.h, WO: y.w, PO: y.p, IMAGES: x.n, KA: pl.ka, KT: pl.kt, MT: pl.mt, ROWS: pl.rows, COLS: pl.cols,
               BLOCKS: pl.blocks, GROUPS: pl.groups, A_AT: a, W_AT: a + w, O_AT: a + w + pl.weights * TILE, Q8: x.q ? 1 : 0, PX: x.tile, WT: wt, ZX: zx, LO: lo, HI8: hi, WMAP: weights ? 1 : 0, WROWS: x.c,
               PAGE: PAGE, ADD: add ? 1 : 0, RELU: top ? 1 : 0, TOP: top || 0, KH: at[:kh], KW: at[:kw], SH: at[:sh], SW: at[:sw], DH: at[:dh],
               DW: at[:dw], PT: at[:pt], PL: at[:pl] }
      raise Error, "#{pl.cols} output blocks a step: too many bias tables" if 2 * pl.cols * 256 > a

      sizes = [y.bytes, x.bytes, *(weights ? [weights.bytes] : [pl.kt * pl.nt * wt, pl.nt * 256])] + (add ? [y.bytes] : [])
      body = "  out_ = data0_#{sizes[0]}; in_ = data1_#{sizes[1]}; wt_ = data2_#{sizes[2]}; #{"bias_ = data3_#{sizes[3]};" unless weights} #{"add_ = data4_#{sizes[4]};" if add}\n  run();\n"
      first = span == x.cb ? "#define FIRST(n) 0\n" : "static const short first_[] = {#{from.map { |b| b * taps }.join(", ")}};\n#define FIRST(n) first_[n]\n"
      finish("hmx_#{"q8" if x.q}conv_#{x}_#{y.c}_k#{at[:kh]}x#{at[:kw]}#{"g#{group}" if group > 1}", TYPES + defs.map { |k, v| "#define #{k} #{v}\n" }.join + first + HMX,
             sizes.each_with_index.map { |n, j| param("unsigned char", n, j) }, body, 0)
    end

    # c -> n channels in groups: the first input block each output block reads, and how many
    def self.spans(c, n, group)
      cg, ng = c / group, n / group
      lohi = (0...n).step(32).map { |j| [j / ng * cg / 32, (([j + 31, n - 1].min / ng + 1) * cg - 1) / 32] }
      span = lohi.map { |lo, hi| hi - lo + 1 }.max
      [lohi.map { |lo, _| [lo, (c + 31) / 32 - span].min }, span]
    end

    # [N, C / group, kh, kw] float32 -> the tiles conv() reads: [output block][input block][tap], tile vector i = inputs 2i and 2i + 1
    def self.pack_weights(data, n, cg, taps, group = 1)
      bits = f16(data)
      from, span = spans(cg * group, n, group)
      zero = [0].pack("v") * 1024
      out = String.new(capacity: from.size * span * taps * TILE, encoding: Encoding::BINARY)
      from.each_with_index do |b0, nb|
        cols = (nb * 32...[nb * 32 + 32, n].min).map { |j| [j, j / (n / group) * cg] } # an output and its group's first input
        (b0...b0 + span).each do |b|
          taps.times do |t|
            tile = nil
            cols.each do |j, c0|
              ([b * 32, c0].max...[b * 32 + 32, c0 + cg].min).each do |c|
                v = bits[(j * cg + c - c0) * taps + t]
                (tile ||= Array.new(1024, 0))[64 * (c % 32 / 2) + c % 2 + 2 * (j % 32)] = v if v != 0
              end
            end
            out << (tile ? tile.pack("v*") : zero)
          end
        end
      end
      out
    end

    # float32 -> an HMX bias table for each 32 outputs: word i's high half is output i's
    def self.pack_biases(data, n)
      b = data ? f16(data) : [0] * n
      (0...n).step(32).map { |i| (Array.new(32) { |j| (b[i + j] || 0) << 16 } + [0] * 32).pack("V*") }.join
    end

    # float32 bytes -> fp16 bits, rounded to even; past fp16's range: refused
    def self.f16(data)
      data.unpack("V*").map do |u|
        s = u >> 16 & 0x8000
        e = (u >> 23 & 255) - 112
        m = u & 0x7FFFFF
        if e >= 1
          r = (e << 10 | m >> 13) + ((m & 0x1FFF) + (m >> 13 & 1) > 0x1000 ? 1 : 0)
          raise Error, "a weight past fp16's range" if r >= 0x7C00

          s | r
        elsif e < -10 then s
        else
          m |= 0x800000
          k = 14 - e
          half = 1 << (k - 1)
          s | ((m >> k) + ((m & (2 * half - 1)) + (m >> k & 1) > half ? 1 : 0))
        end
      end
    end

    # ***** the kernels around it *****

    # w rows of 32 words, transposed: five perfect shuffles
    TRANSPOSE = <<~'C'
      INL void transpose(V* v) {
        V t[32];
        for (int k = 0; k < 5; k++) {
          for (int i = 0; i < 16; i++) { const W2 w = Q6_W_vshuff_VVR(v[i + 16], v[i], -4); t[2 * i] = Q6_V_lo_W(w); t[2 * i + 1] = Q6_V_hi_W(w); }
          for (int i = 0; i < 32; i++) v[i] = t[i];
        }
      }
    C

    # 32 pixels from pixel at on of a channel block of a float32 [N, C, H, W] (or [N, C]): a vector a pixel
    GATHER = <<~'C'
      INL void gather(V* v, const float* from, int cb, int at, int n, int lanes) {
        memset(v, 0, 32 * sizeof *v);
        if (HW == 1) {
          for (int i = 0; i < n; i++) { const float* x = from + (size_t)(at + i) * C + cb * 32; if (lanes == 32) v[i] = *(const UV*)x; else memcpy(v + i, x, lanes * 4); }
          return;
        }
        for (int i = 0, m; i < n; i += m) { /* a run of pixels of one image */
          const int im = (at + i) / HW, px = (at + i) % HW;
          m = HW - px < n - i ? HW - px : n - i;
          for (int c = 0; c < lanes; c++) {
            const float* x = from + ((size_t)im * C + cb * 32 + c) * HW + px;
            if (m == 32) v[c] = *(const UV*)x; else memcpy((float*)(v + c) + i, x, m * 4);
          }
        }
        transpose(v);
      }
    C

    def self.hvx(base, defs, more, sizes, types, units, work, body)
      t = OPS.threads(units, work)
      range = t.positive? ? "  const int per = (#{units} + #{t - 1}) / #{t}, lo = core * per, hi = lo + per < #{units} ? lo + per : #{units};\n" : "  const int lo = 0, hi = #{units};\n"
      finish(base, TYPES + defs.map { |k, v| "#define #{k} #{v}\n" }.join + more, sizes.each_with_index.map { |n, j| param(types[j], n, j) },
             "#{sizes.each_with_index.map { |n, j| "  #{types[j]}* a#{j} = data#{j}_#{n / { "float" => 4, "unsigned char" => 1 }.fetch(types[j])};\n" }.join}#{range}  for (int u = lo; u < hi; u++) {\n#{body}  }\n", t)
    end

    # float32 [N, C, H, W] -> px16; units of 32 pixels of a channel block. The rows of a matrix [N, C] are pixels already
    def self.to_px(g)
      hvx("nx_to_px_#{g}", { C: g.c, HW: g.h * g.w, PIXELS: g.pixels, P: g.p }, TRANSPOSE + GATHER, [g.bytes, g.c * g.pixels * 4], ["unsigned char", "float"],
          g.cb * (g.p / 32), g.c * g.pixels, <<~'C')
            const int cb = u / (P / 32), at = u % (P / 32) * 32, n = PIXELS - at < 32 ? PIXELS - at : 32, lanes = C - cb * 32 < 32 ? C - cb * 32 : 32;
            V v[32];
            gather(v, a1, cb, at, n, lanes);
            V* y = (V*)(a0 + ((size_t)cb * P + at) * 64);
            const V z = Q6_V_vzero();
            for (int i = 0; i < 16; i++)
              y[i] = Q6_Vh_vdeal_Vh(Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(Q6_Vqf32_vadd_VsfVsf(v[2 * i + 1], z), Q6_Vqf32_vadd_VsfVsf(v[2 * i], z))));
          C
    end

    # A convolution of few channels: the kernel's columns as channels (dx * C + c) of a map that is as wide as the output, so that a
    # tile's lanes are used and a (kh, 1) kernel is left. float32 [N, C, H, W] -> that map; units of a row
    def self.fold?(x, at) = at[:kw] > 1 && x.c * at[:kw] <= 32 && at[:sw] <= 2

    # quant: [scale, zero point] for a q8 map
    def self.fold(x, wo, at, quant = nil)
      y = Geom.new(x.c * at[:kw], x.h, wo, x.n, !quant.nil?)
      reach = [(wo - 1) * at[:sw] + (at[:kw] - 1) * at[:dw] + 1 - at[:pl], x.w].max
      nm = hvx("nx_#{"q8" if quant}fold_#{x}_k#{at[:kw]}s#{at[:sw]}", { C: x.c, HI: x.h, WI: x.w, WO: wo, KW: at[:kw], SW: at[:sw], DW: at[:dw], PL: at[:pl], ROW: at[:pl] + reach + 96 },
               TRANSPOSE + (quant ? OnnxDSPConv8.to_words(*quant) : ""), [y.bytes, x.c * x.pixels * 4], ["unsigned char", "float"], x.n * x.h, y.c * y.pixels, <<~C)
                 float row[C][ROW] __attribute__((aligned(128)));
                 memset(row, 0, sizeof row);
                 const float* from = a1 + (size_t)(u / HI) * C * HI * WI + u % HI * WI;
                 for (int c = 0; c < C; c++) {
                   if (u % HI + 2 < HI) fetch(from + ((size_t)c * HI + 2) * WI, WI * 4, 1);
                   memcpy(row[c] + PL, from + (size_t)c * HI * WI, WI * 4);
                 }
                 const V z = Q6_V_vzero();
                 for (int ox = 0; ox < WO; ox += 32) {
                   V v[32];
                   for (int i = 0; i < 32; i++) v[i] = z;
                   for (int dx = 0; dx < KW; dx++) for (int c = 0; c < C; c++) {
                     const float* x = row[c] + ox * SW + dx * DW;
                     v[dx * C + c] = SW == 1 ? *(const UV*)x : Q6_V_lo_W(Q6_W_vdeal_VVR(*(const UV*)(x + 32), *(const UV*)x, -4));
                   }
                   transpose(v);
                   #{"for (int i = 0; i < 32 && ox + i < WO; i += 4) {
                     const V o = bytes(v + i);
                     unsigned char* y = a0 + ((size_t)u * WO + ox + i) * 32;
                     if (ox + i + 3 < WO) *(UV*)y = o; else memcpy(y, &o, (WO - ox - i) * 32);
                   }
                   continue;" if quant}
                   for (int i = 0; i < 32 && ox + i < WO; i += 2) {
                     const V o = Q6_Vh_vdeal_Vh(Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(Q6_Vqf32_vadd_VsfVsf(v[i + 1], z), Q6_Vqf32_vadd_VsfVsf(v[i], z))));
                     unsigned char* y = a0 + ((size_t)u * WO + ox + i) * 64;
                     if (ox + i + 1 < WO) *(UV*)y = o; else memcpy(y, &o, 64);
                   }
                 }
               C
      [nm, y, at.merge(kw: 1, sw: 1, dw: 1, pl: 0)]
    end

    # weights [N, C, kh, kw], an array -> the folded kernel's [N, kw * C, kh]
    def self.fold_weights(w, n, c, kh, kw)
      Array.new(n * c * kh * kw) do |i|
        dy = i % kh
        dx, ch = (i / kh % (kw * c)).divmod(c)
        w[((i / (kh * kw * c) * c + ch) * kh + dy) * kw + dx]
      end
    end

    # px16 -> float32 [N, C, H, W]
    def self.from_px(g)
      hvx("nx_from_px_#{g}", { C: g.c, HW: g.h * g.w, PIXELS: g.pixels, P: g.p }, TRANSPOSE, [g.c * g.pixels * 4, g.bytes], ["float", "unsigned char"],
          g.cb * (g.p / 32), g.c * g.pixels, <<~'C')
            const int cb = u / (P / 32), at = u % (P / 32) * 32, n = PIXELS - at < 32 ? PIXELS - at : 32, lanes = C - cb * 32 < 32 ? C - cb * 32 : 32;
            const V* x = (const V*)(a1 + ((size_t)cb * P + at) * 64);
            const V one = Q6_Vh_vsplat_R(0x3C00);
            V v[32];
            for (int i = 0; i < 16; i++) {
              const W2 w = Q6_Wqf32_vmpy_VhfVhf(Q6_Vh_vshuff_Vh(x[i]), one);
              v[2 * i] = Q6_Vsf_equals_Vqf32(Q6_V_lo_W(w)); v[2 * i + 1] = Q6_Vsf_equals_Vqf32(Q6_V_hi_W(w));
            }
            if (HW == 1) { for (int i = 0; i < n; i++) memcpy(a0 + (size_t)(at + i) * C + cb * 32, v + i, lanes * 4); continue; }
            transpose(v);
            for (int i = 0, m; i < n; i += m) {
              const int im = (at + i) / HW, px = (at + i) % HW;
              m = HW - px < n - i ? HW - px : n - i;
              for (int c = 0; c < lanes; c++) {
                float* y = a0 + ((size_t)im * C + cb * 32 + c) * HW + px;
                if (m == 32) *(UV*)y = v[c]; else memcpy(y, (const float*)(v + c) + i, m * 4);
              }
            }
          C
    end

    # out = a + b, a clamped to 0 .. top (fp16 bits), or both: over whole planes
    def self.elementwise(g, add: false, top: nil)
      n = g.cb * g.p / 2
      hvx("nx_px_ew_#{g}", { NV: n }, "", [g.bytes] * (add ? 3 : 2), ["unsigned char"] * 3, (n + 255) / 256, n * 64, <<~C)
        const int end = (u + 1) * 256 < NV ? (u + 1) * 256 : NV;
        for (int i = u * 256; i < end; i++) {
          V v = ((const V*)a1)[i];
          #{"v = add_hf(v, ((const V*)a2)[i]);" if add}
          #{"v = Q6_Vh_vmin_VhVh(Q6_Vh_vmax_VhVh(v, Q6_V_vzero()), Q6_Vh_vsplat_R(#{top}));" if top}
          ((V*)a0)[i] = v;
        }
      C
    end

    # a depthwise convolution [+ add] [clamped]: parameters as conv()'s; sums in qf32; units of an output row of a channel block.
    # mean: an average pool instead (parameters out, x), over the window's pixels inside the map, or :padded, the padding too
    def self.depthwise(x, y, at, add: false, top: nil, mean: nil)
      taps = at[:kh] * at[:kw]
      sizes = [y.bytes, x.bytes] + (mean ? [] : [y.cb * taps * 128, y.cb * 128]) + (add ? [y.bytes] : [])
      hvx("nx_px_#{mean ? "avg" : "dw"}_#{x}_k#{at[:kh]}x#{at[:kw]}",
          { HI: x.h, WI: x.w, PI: x.p, IMAGES: x.n, HO: y.h, WO: y.w, PO: y.p, KH: at[:kh], KW: at[:kw], SH: at[:sh], SW: at[:sw], DH: at[:dh], DW: at[:dw],
            PT: at[:pt], PL: at[:pl], Y0: mean == :padded ? -at[:pt] : 0, Y1: x.h + (mean == :padded ? at[:pb] : 0), X0: mean == :padded ? -at[:pl] : 0,
            X1: x.w + (mean == :padded ? at[:pr] : 0) }, <<~'C', sizes, ["unsigned char"] * 5, y.cb * y.n * y.h, y.cb * y.pixels * taps * 32, <<~D)
              static const unsigned char none[WI * 64 + 128] __attribute__((aligned(128)));
              INL V pixel(const unsigned char* r, int x) { return x < 0 || x >= WI ? Q6_V_vzero() : *(const UV*)(r + x * 64); }
              INL int floor_div(int a, int b) { return a >= 0 ? a / b : -((b - 1 - a) / b); }
              INL int inside(int from, int k, int d, int lo, int hi) { int n = 0; for (int i = 0; i < k; i++) n += from + i * d >= lo && from + i * d < hi; return n; }
              INL V share(int taps) { union { float f; int i; } c = {1.0f / (float)taps}; return Q6_V_vsplat_R(c.i); }
            C
              const int cb = u / (IMAGES * HO), im = u / HO % IMAGES, oy = u % HO;
              const unsigned char *x = a1 + ((size_t)cb * PI + (size_t)im * HI * WI) * 64, *r[KH];
              for (int dy = 0; dy < KH; dy++) { const int iy = oy * SH + dy * DH - PT; r[dy] = iy < 0 || iy >= HI ? none : x + (size_t)iy * WI * 64; }
              { const int next = (oy + 1) * SH + (KH - 1) * DH - PT; if (next > 0 && next < HI) fetch(x + (size_t)next * WI * 64, WI * 64, 1); }
              const V one = Q6_Vh_vsplat_R(0x3C00), zero = Q6_V_vzero(), top = Q6_Vh_vsplat_R(#{top || 0});
              #{mean ? "const int across = inside(oy * SH - PT, KH, DH, Y0, Y1); const V all = share(across * KW);" : "const V* w = (const V*)a2 + cb * KH * KW; const W2 b = Q6_Wqf32_vmpy_VhfVhf(((const V*)a3)[cb], one);"}
              /* pixels first .. last take every tap from inside the row */
              const int first = (PL + SW - 1) / SW, last = floor_div(WI - 1 + PL - (KW - 1) * DW, SW);
              for (int ox = 0; ox < WO; ox += 2) {
                V #{mean ? "p = zero, q = zero" : "p = Q6_V_lo_W(b), q = Q6_V_hi_W(b)"};
                const int in = ox >= first && ox + 1 <= last;
                for (int dy = 0; dy < KH; dy++) for (int dx = 0; dx < KW; dx++) {
                  const int ix = ox * SW + dx * DW - PL;
                  const V v = in ? (SW == 1 ? *(const UV*)(r[dy] + ix * 64) : halves(*(const UV*)(r[dy] + ix * 64), *(const UV*)(r[dy] + (ix + SW) * 64)))
                                 : halves(pixel(r[dy], ix), pixel(r[dy], ix + SW));
                  const W2 m = Q6_Wqf32_vmpy_VhfVhf(v, #{mean ? "one" : "w[dy * KW + dx]"});
                  p = Q6_Vqf32_vadd_Vqf32Vqf32(p, Q6_V_lo_W(m)); q = Q6_Vqf32_vadd_Vqf32Vqf32(q, Q6_V_hi_W(m));
                }
                #{"/* lanes 0 .. 15 are the first pixel's channels, 16 .. 31 the second's */
                V k = all;
                if (!in) {
                  const int n = inside(ox * SW - PL, KW, DW, X0, X1), m = inside((ox + 1) * SW - PL, KW, DW, X0, X1);
                  k = Q6_V_vmux_QVV(Q6_Q_vsetq_R(64), share(across * n), share(across * (m ? m : 1)));
                }
                p = Q6_Vqf32_vmpy_VsfVsf(Q6_Vsf_equals_Vqf32(p), k); q = Q6_Vqf32_vmpy_VsfVsf(Q6_Vsf_equals_Vqf32(q), k);" if mean}
                V o = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(q, p));
                const size_t at = ((size_t)cb * PO + ((size_t)im * HO + oy) * WO + ox) * 64;
                #{"o = add_hf(o, *(const UV*)(a4 + at));" if add}
                #{"o = Q6_Vh_vmin_VhVh(Q6_Vh_vmax_VhVh(o, zero), top);" if top}
                if (ox + 1 < WO) *(UV*)(a0 + at) = o; else memcpy(a0 + at, &o, 64);
              }
              (void)zero; (void)top;
            D
    end

    # [C, 1, kh, kw] float32 -> [channel block][tap] vectors, both halves the block's 32 channels; and biases the same way
    def self.pack_depthwise(data, c, taps)
      bits = data ? f16(data) : [0] * (c * taps)
      (0...c).step(32).flat_map { |c0| (0...taps).map { |t| (Array.new(32) { |i| c0 + i < c ? bits[(c0 + i) * taps + t] : 0 } * 2).pack("v*") } }.join
    end

    # the largest of a window's pixels inside the map; units of an output row of a channel block. Fp16 bits are compared as integers
    # after the negative ones are flipped into two's complement's order
    def self.max_pool(x, y, at)
      hvx("nx_px_max_#{x}", { HI: x.h, WI: x.w, PI: x.p, IMAGES: x.n, HO: y.h, WO: y.w, PO: y.p, KH: at[:kh], KW: at[:kw], SH: at[:sh], SW: at[:sw], DH: at[:dh],
                                              DW: at[:dw], PT: at[:pt], PL: at[:pl] }, <<~'C', [y.bytes, x.bytes], ["unsigned char"] * 2, y.cb * y.n * y.h, y.cb * y.pixels * at[:kh] * at[:kw] * 32, <<~'D')
        INL V order(V v) { return Q6_V_vxor_VV(v, Q6_Vuh_vlsr_VuhR(Q6_Vh_vasr_VhR(v, 15), 1)); }
      C
        /* the rows' maximum first, then along the row */
        const int cb = u / (IMAGES * HO), im = u / HO % IMAGES, oy = u % HO;
        const unsigned char* x = a1 + ((size_t)cb * PI + (size_t)im * HI * WI) * 64;
        const V least = Q6_Vh_vsplat_R(-32768);
        V row[(WI + 1) / 2 + 1];
        int any = 0;
        if (oy + 1 < HO) fetch(x + (size_t)((oy + 1) * SH + (KH - 1) * DH - PT - SH + 1 < 0 ? 0 : (oy + 1) * SH + (KH - 1) * DH - PT - SH + 1) * WI * 64, WI * 64, SH);
        for (int dy = 0; dy < KH; dy++) {
          const int iy = oy * SH + dy * DH - PT;
          if (iy < 0 || iy >= HI) continue;
          const UV* r = (const UV*)(x + (size_t)iy * WI * 64);
          for (int i = 0; i < (WI + 1) / 2; i++) { const V v = order(r[i]); row[i] = any ? Q6_Vh_vmax_VhVh(row[i], v) : v; }
          any = 1;
        }
        for (int ox = 0; ox < WO; ox++) {
          V m = least;
          for (int dx = 0; dx < KW; dx++) {
            const int ix = ox * SW + dx * DW - PL;
            if (ix >= 0 && ix < WI) m = Q6_Vh_vmax_VhVh(m, *(const UV*)((const char*)row + ix * 64));
          }
          V t = order(m);
          memcpy(a0 + ((size_t)cb * PO + ((size_t)im * HO + oy) * WO + ox) * 64, &t, 64);
        }
      D
    end

    # the mean over each image's pixels: px16 of one pixel an image
    def self.mean(x)
      y = Geom.new(x.c, 1, 1, x.n)
      hvx("nx_px_mean_#{x}", { HW: x.h * x.w, PI: x.p, PO: y.p, IMAGES: x.n }, "", [y.bytes, x.bytes], ["unsigned char"] * 2, x.cb * x.n, x.cb * x.p * 32, <<~C)
        const UV* x = (const UV*)(a1 + ((size_t)(u / IMAGES) * PI + (size_t)(u % IMAGES) * HW) * 64);
        const V one = Q6_Vh_vsplat_R(0x3C00);
        V p = Q6_V_vzero(), q = p;
        for (int i = 0; i < (HW + 1) / 2; i++) {
          V v = x[i];
          if (2 * i + 1 == HW) v = Q6_V_vand_VV(v, low_half());
          const W2 w = Q6_Wqf32_vmpy_VhfVhf(v, one);
          p = Q6_Vqf32_vadd_Vqf32Vqf32(p, Q6_V_lo_W(w)); q = Q6_Vqf32_vadd_Vqf32Vqf32(q, Q6_V_hi_W(w));
        }
        union { float f; int i; } c = {#{OPS.fmt(1.0 / (x.h * x.w))}};
        const V k = Q6_V_vsplat_R(c.i);
        /* lanes 0 .. 15 are the first pixel's channels, 16 .. 31 the second's */
        p = Q6_Vqf32_vadd_Vqf32Vqf32(p, Q6_V_vror_VR(p, 64)); q = Q6_Vqf32_vadd_Vqf32Vqf32(q, Q6_V_vror_VR(q, 64));
        p = Q6_Vqf32_vmpy_VsfVsf(Q6_Vsf_equals_Vqf32(p), k); q = Q6_Vqf32_vmpy_VsfVsf(Q6_Vsf_equals_Vqf32(q), k);
        const V o = Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(q, p));
        memcpy(a0 + ((size_t)(u / IMAGES) * PO + u % IMAGES) * 64, &o, 64);
      C
    end
  end
end
