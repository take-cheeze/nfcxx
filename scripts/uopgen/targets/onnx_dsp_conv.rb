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
    VTCM_KB = 3072 # for the kernels' operands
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

    # Another way to cut a map into tiles, for kernels taller than their stride: a tile holds whole output rows (across: tiles a row; or
    # each: rows a tile, down rows apart, 1 image), so the tile a row lower reads the same operands but for its last sh rows. With the operands
    # as [across][input row][dx][block], a tile's kernel is a window of them that slides down. It costs the lanes past a row's end.
    Slide = Struct.new(:across, :down, :each, :sh, :kh, :row) do # row: operand tiles an input row
      def self.of(x, y, at)
        return nil unless x.n == 1 && at[:dh] == 1 && at[:kh] > at[:sh]

        each = 1
        each *= 2 while y.w * each * 2 <= y.tile
        new((y.w + y.tile - 1) / y.tile, (y.h + each - 1) / each, each, at[:sh], at[:kh], at[:kw] * x.cb)
      end

      def tiles = across * down
      def lines(rows) = rows / across * sh + kh - sh # input rows of a step
    end

    # mt tile rows of ka columns, nt output blocks that read kt of them each; rows: tile rows a step, cols: output blocks a step
    Plan = Struct.new(:mt, :kt, :nt, :ka, :rows, :cols, :q, :slide) do
      def acts = slide ? slide.across * slide.lines(rows) * slide.row : ka * rows
      def blocks = (mt + rows - 1) / rows
      def groups = (nt + cols - 1) / cols
      def steps = blocks * groups
      def slots(n) = n > 1 ? 2 : 1
      def weights = (kt * cols * slots(groups) + (q ? 1 : 0)) / (q ? 2 : 1) # (an int8 weight tile is half a tile)
      def tiles = acts * slots(blocks) + weights + 2 * rows * cols
      # microseconds, roughly: a step's operands (the activations' tiles by the threads, the weights by DMA) are made beside the products of
      # the one before and the results of the one before that; the first and the last step wait for theirs
      def cost
        made, wts, mul = acts * 0.03, kt * cols * (q ? 0.045 : 0.09), kt * rows * cols * (q ? 0.008 : 0.012)
        [made, wts].max + mul + (steps - 1) * [mul, blocks > 1 ? made / groups : 0, groups > 1 ? wts : 0].max + rows * cols * 0.03 + 1.5 * (steps + 2)
      end
    end

    def self.plan(mt, kt, nt, ka: kt, q: nil, slide: nil, tiles: VTCM_KB * 1024 / TILE - TABLES)
      best = nil
      (1..[nt, TABLES * TILE / 512].min).each do |cols| # (two tables of 256 bytes an output block)
        (slide ? slide.across : 1).step(mt, slide ? slide.across : 1) do |rows|
          p = Plan.new(mt, kt, nt, ka, rows, cols, q, slide)
          break if p.acts + kt * cols / (q ? 2 : 1) + 2 * rows * cols > tiles

          best = p if p.tiles <= tiles && (best.nil? || p.cost < best.cost)
        end
      end
      raise Error, "a kernel of #{ka} x 32 inputs does not fit VTCM" unless best || slide
      best
    end

    # the cheaper of the two ways to cut the map. Its weights are in the order [output block][tap][input block] if it slides
    def self.plan_of(x, y, at, group: 1)
      taps = at[:kh] * at[:kw]
      span = spans(x.c, y.c, group)[1]
      slide = span == x.cb ? Slide.of(x, y, at) : nil
      plans = [plan(y.p / y.tile, taps * span, y.cb, ka: taps * x.cb, q: x.q)]
      plans << plan(slide.tiles, taps * span, y.cb, ka: taps * x.cb, q: x.q, slide: slide) if slide
      plans.compact.min_by(&:cost)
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
      void* g_scratch(int core, unsigned bytes); /* VTCM for a thread, or null */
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
      INL unsigned char* slot_a(int s) { return vt + A_AT + (size_t)(BLOCKS > 1 ? s / GROUPS & 1 : 0) * ACTS * 2048; }
      INL unsigned char* slot_w(int s) { return vt + W_AT + (size_t)(GROUPS > 1 ? s & 1 : 0) * COLS * KT * WT; }
      INL unsigned char* slot_b(int s) { return vt + (GROUPS > 1 ? s & 1 : 0) * COLS * 256; }
      INL unsigned char* slot_o(int s) { return vt + O_AT + (size_t)(s & 1) * ROWS * COLS * 2048; }

      /* pixels at[0 ..] of a channel block, -1: outside the map */
      #if Q8
      INL V pixels(const unsigned char* x, const int* at) {
        V v[4];
        for (int i = 0; i < 4; i++) v[i] = at[i] < 0 ? Q6_Vb_vsplat_R(ZX) : *(const UV*)(x + at[i] * 32);
        return quarters(v[0], v[1], v[2], v[3]);
      }
      #else
      INL V pixels(const unsigned char* x, const int* at) {
        const int p = at[0], q = at[1];
        const V u = p < 0 ? Q6_V_vzero() : *(const UV*)(x + p * 64), v = q < 0 ? Q6_V_vzero() : *(const UV*)(x + q * 64);
        return Q6_V_lo_W(Q6_W_vshuff_VVR(v, u, -2));
      }
      #endif
      #if Q8
      #define ROWS2(v) (v)
      #define EVERY2(u, v) Q6_V_lo_W(Q6_W_vdeal_VVR(v, u, -32))
      #else  /* pixels p, p + 1 or p, p + 2: their channels alternating */
      #define ROWS2(v) Q6_Vh_vshuff_Vh(v)
      #define EVERY2(u, v) Q6_V_lo_W(Q6_W_vshuff_VVR(v, u, -2))
      #endif
      #if SLIDE
      #define TILES(s) (ACROSS * (rows_of(s) / ACROSS * SH + KH - SH)) /* the units of a step's operands */
      /* the operands of input row q of the step whose first output row is s0, in the lanes of the rows' k-th tile */
      static void prep_a(unsigned char* a, int k, int q, int s0) {
      #else
      #define TILES(s) (rows_of(s) * KH)
      /* tile row t of the map, the taps of kernel row dy: into tile row r of the slot */
      static void prep_a(unsigned char* a, int r, int t, int dy) {
      #endif
        enum { PV = PX / 16 }; /* pixels a vector */
        /* the tile's pixels as pieces of output rows: from, count, the input row's first pixel (-1: outside the map), the first column */
        struct { int i, n, row, ox; } piece[PX + 1]; int pieces = 0;
        unsigned idle = 0; /* vectors without a pixel */
        #if SLIDE
        for (int j = 0; j < EACH; j++) {
          enum { L = PX / EACH }; /* lanes a row */
          const int y = s0 * SH + q + j * DOWN * SH - PT, n = MIN(WO - k * PX, L);
          piece[pieces].i = j * L; piece[pieces].n = n; piece[pieces].ox = k * PX; piece[pieces++].row = y >= 0 && y < HI ? y * WI : -1;
          if (n < L) { piece[pieces].i = j * L + n; piece[pieces].n = L - n; piece[pieces].ox = 0; piece[pieces++].row = -1; }
          for (int v = (j * L + n + PV - 1) / PV; v < (j + 1) * L / PV; v++) idle |= 1u << v;
        }
        #else
        {
          const int first = t * PX;
          int im = first / (HO * WO), oy = first / WO % HO, ox = first % WO;
          for (int i = 0; i < PX; pieces++) {
            const int y = oy * SH + dy * DH - PT, m = MIN(WO - ox, PX - i);
            piece[pieces].i = i; piece[pieces].n = m; piece[pieces].ox = ox;
            piece[pieces].row = im < IMAGES && y >= 0 && y < HI ? (im * HI + y) * WI : -1;
            i += m; ox = 0;
            if (++oy == HO) oy = 0, im++;
          }
        }
        #endif
        for (int dx = 0; dx < KW; dx++) {
          /* the vectors whose pixels are SW apart in one row, as runs; the others (at an edge, or of two rows) pixel by pixel */
          struct { int i, n, from; } run[PX + 1]; int runs = 0, at[16][PV], odd[16], odds = 0;
          unsigned done = idle;
          #if !SLIDE
          if (ALONG) run[0].i = 0, run[0].n = 16, run[0].from = t * PX, runs = 1, done = 0xFFFF; /* (padding for padding) */
          #endif
          for (int k = 0; k < pieces && SW <= 2 && !ALONG; k++) {
            if (piece[k].row < 0) continue;
            const int i0 = piece[k].i, x0 = piece[k].ox * SW + dx * DW - PL;
            const int lo = i0 + (x0 < 0 ? (SW - 1 - x0) / SW : 0), hi = x0 < WI ? i0 + MIN(piece[k].n, (WI - 1 - x0) / SW + 1) : 0;
            const int v0 = (lo + PV - 1) / PV, v1 = hi / PV;
            if (v0 >= v1) continue;
            run[runs].i = v0; run[runs].n = v1 - v0; run[runs++].from = piece[k].row + x0 + (v0 * PV - i0) * SW;
            done |= ((1u << (v1 - v0)) - 1) << v0;
          }
          for (int v = 0, k = 0; v < 16; v++) {
            if (done >> v & 1) continue;
            for (int j = 0; j < PV; j++) {
              const int i = v * PV + j;
              while (i >= piece[k].i + piece[k].n) k++;
              const int x = (piece[k].ox + i - piece[k].i) * SW + dx * DW - PL;
              at[odds][j] = piece[k].row >= 0 && (unsigned)x < WI ? piece[k].row + x : -1;
            }
            odd[odds++] = v;
          }
          for (int c = 0; c < CB; c++) {
            const unsigned char* x = in_ + (size_t)c * PI * (2048 / PX);
            #if SLIDE
            V* o = (V*)(a + ((((size_t)k * LINES + q) * KW + dx) * CB + c) * 2048);
            #else
            V* o = (V*)(a + ((size_t)r * KA + c * KH * KW + dy * KW + dx) * 2048);
            #endif
            for (int j = 0; j < runs; j++) {
              const UV* restrict from = (const UV*)(x + run[j].from * (2048 / PX));
              V* restrict to = o + run[j].i;
              const int n = run[j].n;
              for (int i = 0; i < n; i++) to[i] = SW == 1 ? ROWS2(from[i]) : EVERY2(from[2 * i], from[2 * i + 1]);
            }
            for (int i = 0; i < odds; i++) o[odd[i]] = pixels(x, at[i]);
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
        (void)w; /* (the DMA engine brings the weights) */
        *(V*)b = *(const V*)(bias_ + n * 256); *(V*)(b + 128) = *(const V*)(bias_ + n * 256 + 128);
        #endif
      }
      /* step s's weights, in one piece: the DMA engine copies them while the threads work (23 GB/s; l2fetch and three threads: 14) */
      /* dma: */
      static struct desc { struct desc* next; unsigned ctl; const void* from; void* to; } dma_[W_DMA] __attribute__((aligned(32)));
      static void dma_start(unsigned char* to, const unsigned char* from, size_t bytes) {
        for (int i = 0; bytes; i++) {
          const size_t n = MIN(bytes, 65536);
          struct desc* d = dma_ + i;
          d->next = 0; d->ctl = (unsigned)n | 1u << 30; d->from = from; d->to = to;
          if (i) __asm__ volatile("release(%0):at\n\tdmlink(%1, %0)" ::"r"(d), "r"(d - 1) : "memory");
          else __asm__ volatile("release(%0):at\n\tdmstart(%0)" ::"r"(d) : "memory");
          from += n; to += n; bytes -= n;
        }
      }
      static void dma_wait(void) { unsigned st; __asm__ volatile("%0 = dmwait" : "=r"(st) :: "memory"); (void)st; }
      /* :dma */
      /* a vector of results at offset at of the maps */
      INL V result(V v, size_t at) {
        #if Q8
        if (LO > 0 || HI8 < 255) v = Q6_Vub_vmin_VubVub(Q6_Vub_vmax_VubVub(v, Q6_Vb_vsplat_R(LO)), Q6_Vb_vsplat_R(HI8));
        #else
        v = Q6_Vh_vdeal_Vh(v);
        #if ADD
        v = add_hf(v, *(const UV*)(add_ + at));
        #endif
        #if RELU  /* fp16 bits order as 16-bit integers from 0 up, and every negative is below 0 */
        v = Q6_Vh_vmin_VhVh(Q6_Vh_vmax_VhVh(v, Q6_V_vzero()), Q6_Vh_vsplat_R(TOP));
        #endif
        #endif
        (void)at;
        return v;
      }
      #if SLIDE
      /* v's first n < 128 bytes to p, and nothing beside them: another thread may write there */
      INL void store_part(unsigned char* p, V v, int n) {
        const int o = (int)((uintptr_t)p & 127);
        V* to = (V*)(p - o);
        v = Q6_V_vlalign_VVR(v, v, o);
        HVX_VectorPred before = Q6_Q_vsetq_R(o); /* (o = 0: none) */
        if (o + n >= 128) { if (o + n > 128) Q6_vmem_QRIV(Q6_Q_vsetq_R(o + n - 128), to + 1, v); Q6_vmem_QnRIV(before, to, v); }
        else Q6_vmem_QRIV(Q6_Q_and_QQn(Q6_Q_vsetq_R(o + n), before), to, v);
      }
      static void unpack(int s, int n) {
        enum { PV = PX / 16, L = PX / EACH, B = 2048 / PX };
        const int s0 = s / GROUPS * (ROWS / ACROSS), nb = s % GROUPS * COLS + n;
        const V* a = (const V*)(slot_o(s) + (size_t)n * ROWS * 2048);
        for (int t = 0; t < rows_of(s); t++, a += 16)
          for (int j = 0; j < EACH; j++) {
            const int k = t % ACROSS, r = s0 + t / ACROSS + j * DOWN, m = MIN(WO - k * PX, L);
            if (r >= HO) continue;
            const V* v = a + j * L / PV;
            size_t at = ((size_t)nb * PO + r * WO + k * PX) * B;
            for (int i = 0; i < m / PV; i++, at += 128) *(UV*)(out_ + at) = result(v[i], at);
            if (m % PV) store_part(out_ + at, result(v[m / PV], at), m % PV * B);
          }
      }
      #else
      static void unpack(int s, int n) {
        const int t0 = s / GROUPS * ROWS, nb = s % GROUPS * COLS + n;
        const size_t at = ((size_t)nb * PO + t0 * PX) * (2048 / PX);
        const V* a = (const V*)(slot_o(s) + (size_t)n * ROWS * 2048);
        for (int i = 0; i < rows_of(s) * 16; i++) *(V*)(out_ + at + i * 128) = result(a[i], at + i * 128);
      }
      #endif
      static void unit(int u) {
        const int s = phase;
        #if SLIDE
        if (u < nprep_a) { prep_a(slot_a(s), u % ACROSS, u / ACROSS, s / GROUPS * (ROWS / ACROSS)); return; }
        #else
        if (u < nprep_a) { prep_a(slot_a(s), u / KH, s / GROUPS * ROWS + u / KH, u % KH); return; }
        #endif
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
              #if SLIDE
              const size_t from = ((size_t)(t % ACROSS) * LINES + t / ACROSS * SH) * KW * CB;
              #else
              const size_t from = (size_t)t * KA + FIRST(s % GROUPS * COLS + n);
              #endif
              multiply(slot_a(s) + from * 2048, slot_w(s) + (size_t)n * KT * WT, KT);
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
          nprep_a = live && s % GROUPS == 0 ? TILES(s) : 0;
          nprep_w = live && (GROUPS > 1 || s == 0) ? cols_of(s) : 0;
          nunits = nprep_a + nprep_w + (s >= 2 ? cols_of(s - 2) : 0);
          next_unit = 0;
          __asm__ volatile("barrier" ::: "memory");
          const int loads = nprep_w && !WMAP;
          if (loads) dma_start(slot_w(s), wt_ + (size_t)(s % GROUPS) * COLS * KT * WT, (size_t)nprep_w * KT * WT);
          g_pool_run(helper, 0, g_pool_size() > 1 ? g_pool_size() - 1 : 1, matrix, 0);
          if (loads) dma_wait();
        }
      }
    C

    # vtcm-access: dsp_graph.rb may put these kernels' maps in VTCM
    # shares: parameters whose region the result (parameter 0) may take over
    def self.finish(base, src, sig, body, threads, shares: [], ieee: false)
      src = src.sub("typedef HVX_Vector V;", "#{OPS::IEEE_ON}typedef HVX_Vector V;") if ieee
      maps = sig.each_index.select { |j| sig[j].start_with?("unsigned char*") }
      src = "/* vtcm-access: #{maps.join(",")} */\n#{src}" unless maps.empty?
      src = "/* in-place: #{shares.join(",")} */\n#{src}" unless shares.empty?
      core = "#{src}\n__attribute__((noinline)) void KNAME(#{sig.join(", ")}#{", const int core" if threads.positive?}) {\n#{body}}\n#{OPS::IEEE_OFF if ieee}"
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
      pl = plan_of(x, y, at, group: group)
      sl = pl.slide
      wt = x.q ? 1024 : TILE
      a, w = TABLES * TILE, pl.acts * pl.slots(pl.blocks) * TILE
      defs = { CB: x.cb, HI: x.h, WI: x.w, PI: x.p, NT: y.cb, HO: y.h, WO: y.w, PO: y.p, IMAGES: x.n, KA: pl.ka, KT: pl.kt, MT: pl.mt, ROWS: pl.rows, COLS: pl.cols,
               BLOCKS: pl.blocks, GROUPS: pl.groups, A_AT: a, W_AT: a + w, O_AT: a + w + pl.weights * TILE, Q8: x.q ? 1 : 0, PX: x.tile, WT: wt, W_DMA: (pl.kt * pl.cols * wt + 65_535) / 65_536, ZX: zx, LO: lo, HI8: hi, WMAP: weights ? 1 : 0, WROWS: x.c,
               ALONG: at.values_at(:kh, :kw, :sh, :sw, :pt, :pl) == [1, 1, 1, 1, 0, 0] && x.p == y.p ? 1 : 0, PAGE: PAGE, ADD: add ? 1 : 0, RELU: top ? 1 : 0, TOP: top || 0, KH: at[:kh], KW: at[:kw], SH: at[:sh], SW: at[:sw], DH: at[:dh],
               DW: at[:dw], PT: at[:pt], PL: at[:pl], ACTS: pl.acts, SLIDE: sl ? 1 : 0 }
      defs.merge!(ACROSS: sl.across, DOWN: sl.down, EACH: sl.each, LINES: sl.lines(pl.rows)) if sl
      raise Error, "#{pl.cols} output blocks a step: too many bias tables" if 2 * pl.cols * 256 > a

      sizes = [y.bytes, x.bytes, *(weights ? [weights.bytes] : [pl.kt * pl.nt * wt, pl.nt * 256])] + (add ? [y.bytes] : [])
      body = "  out_ = data0_#{sizes[0]}; in_ = data1_#{sizes[1]}; wt_ = data2_#{sizes[2]}; #{"bias_ = data3_#{sizes[3]};" unless weights} #{"add_ = data4_#{sizes[4]};" if add}\n  run();\n"
      first = span == x.cb ? "#define FIRST(n) 0\n" : "static const short first_[] = {#{from.map { |b| b * taps }.join(", ")}};\n#define FIRST(n) first_[n]\n"
      finish("hmx_#{"q8" if x.q}conv_#{x}_#{y.c}_k#{at[:kh]}x#{at[:kw]}#{"g#{group}" if group > 1}", TYPES + defs.map { |k, v| "#define #{k} #{v}\n" }.join + first + HMX,
             sizes.each_with_index.map { |n, j| param("unsigned char", n, j) }, body, 0, shares: add ? [sizes.size - 1] : [])
    end

    # c -> n channels in groups: the first input block each output block reads, and how many
    def self.spans(c, n, group)
      cg, ng = c / group, n / group
      lohi = (0...n).step(32).map { |j| [j / ng * cg / 32, (([j + 31, n - 1].min / ng + 1) * cg - 1) / 32] }
      span = lohi.map { |lo, hi| hi - lo + 1 }.max
      [lohi.map { |lo, _| [lo, (c + 31) / 32 - span].min }, span]
    end

    # tiles [block][tap] joined, or [tap][block] for a plan that slides
    def self.in_order(tiles, taps, slide) = slide ? tiles.each_slice(taps).to_a.transpose.join : tiles.join

    # [N, C / group, kh, kw] float32 -> the tiles conv() reads: [output block][input block][tap] (slide: [tap][input block]), tile vector i =
    # inputs 2i and 2i + 1
    def self.pack_weights(data, n, cg, taps, group = 1, slide: false)
      bits = f16(data)
      from, span = spans(cg * group, n, group)
      zero = [0].pack("v") * 1024
      out = String.new(capacity: from.size * span * taps * TILE, encoding: Encoding::BINARY)
      from.each_with_index do |b0, nb|
        cols = (nb * 32...[nb * 32 + 32, n].min).map { |j| [j, j / (n / group) * cg] } # an output and its group's first input
        tiles = (b0...b0 + span).flat_map do |b|
          Array.new(taps) do |t|
            tile = nil
            cols.each do |j, c0|
              ([b * 32, c0].max...[b * 32 + 32, c0 + cg].min).each do |c|
                v = bits[(j * cg + c - c0) * taps + t]
                (tile ||= Array.new(1024, 0))[64 * (c % 32 / 2) + c % 2 + 2 * (j % 32)] = v if v != 0
              end
            end
            tile ? tile.pack("v*") : zero
          end
        end
        out << in_order(tiles, taps, slide)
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

    # log2 n perfect shuffles of n vectors, all in registers (an array from step to step cost 20 cycles a shuffle): each moves the highest bit
    # of a vector's index to the lowest place of a lane's, and a lane's highest to the lowest place of a vector's. size: bytes an element
    def self.turn(n, size)
      v = (0...n).map { |i| "a#{i}" }
      code = +"INL void turn#{n}(const V* from, int step, V* to, int by) {\n"
      n.times { |i| code << "  const V a#{i} = from[#{i} * step];\n" }
      Math.log2(n).to_i.times do |k|
        v = (0...n / 2).flat_map do |i|
          code << "  const W2 w#{k}_#{i} = Q6_W_vshuff_VVR(#{v[i + n / 2]}, #{v[i]}, -#{size});\n"
          ["Q6_V_lo_W(w#{k}_#{i})", "Q6_V_hi_W(w#{k}_#{i})"]
        end
      end
      n.times { |i| code << "  to[#{i} * by] = #{v[i]};\n" }
      code << "}\n"
    end

    # w rows of 32 words, transposed: five perfect shuffles
    TRANSPOSE = turn(4, 4) + turn(8, 4) + <<~'C'
      INL void transpose(V* v) {
        V t[32];
        for (int g = 0; g < 4; g++) turn8(v + g, 4, t + g * 8, 1);
        for (int m = 0; m < 8; m++) turn4(t + m, 8, v + m * 4, 1);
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

    def self.hvx(base, defs, more, sizes, types, units, work, body, shares: [], ieee: false)
      t = OPS.threads(units, work)
      range = t.positive? ? "  const int per = (#{units} + #{t - 1}) / #{t}, lo = core * per, hi = lo + per < #{units} ? lo + per : #{units};\n" : "  const int core = 0, lo = 0, hi = #{units}; (void)core;\n"
      finish(base, TYPES + defs.map { |k, v| "#define #{k} #{v}\n" }.join + more, sizes.each_with_index.map { |n, j| param(types[j], n, j) },
             "#{sizes.each_with_index.map { |n, j| "  #{types[j]}* a#{j} = data#{j}_#{n / { "float" => 4, "unsigned char" => 1 }.fetch(types[j])};\n" }.join}#{range}  for (int u = lo; u < hi; u++) {\n#{body}  }\n", t, shares: shares, ieee: ieee)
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
      nm = hvx("nx_#{"q8" if quant}fold_#{x}_k#{at[:kw]}s#{at[:sw]}", { C: x.c, HI: x.h, WI: x.w, WO: wo, KW: at[:kw], SW: at[:sw], DW: at[:dw], PL: at[:pl], ROW: at[:pl] + reach },
               turn(4, quant ? 1 : 2) + turn(8, quant ? 1 : 2) + (quant ? OnnxDSPConv8.to_words(*quant) : ""), [y.bytes, x.c * x.pixels * 4], ["unsigned char", "float"], x.n * x.h, y.c * y.pixels, <<~C)
                 enum { E = #{quant ? 1 : 2}, LANES = 128 / E, PXV = LANES / 32 }; /* bytes an element, elements and pixels a vector */
                 unsigned char row[C][(ROW + WI + 2 * LANES) / LANES * 128] __attribute__((aligned(128)));
                 const V none = Q6_Vb_vsplat_R(#{quant ? quant[1] : 0}), z = Q6_V_vzero(); (void)z;
                 for (int c = 0; c < C; c++) for (unsigned i = 0; i < sizeof row[0] / 128; i++) ((V*)row[c])[i] = none;
                 const float* from = a1 + ((size_t)(u / HI) * C * HI + u % HI) * WI;
                 if (u == lo || u % 8 == 0) for (int c = 0; c < C; c++) { /* 8 rows of a channel at a time: a request a row was slower */
                   const int at = u == lo ? u % HI : u % HI + 8, n = u == lo ? 16 : 8;
                   if (at < HI) fetch(a1 + ((size_t)(u / HI) * C * HI + (size_t)c * HI + at) * WI, WI * 4, HI - at < n ? HI - at : n);
                 }
                 for (int c = 0; c < C; c++) {
                   const UV* x = (const UV*)(from + (size_t)c * HI * WI);
                   for (int i = 0; i < WI; i += LANES) { /* a vector of the row in #{quant ? "8" : "16"} bits */
                     V v[LANES / 32];
                     for (int k = 0; k < LANES / 32; k++) {
                       const int left = WI - i - 32 * k;
                       v[k] = z;
                       if (left >= 32) v[k] = x[i / 32 + k]; else if (left > 0) memcpy(v + k, x + i / 32 + k, left * 4);
                     }
                     V o = #{quant ? "bytes(v)" : "Q6_Vh_vdeal_Vh(Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(Q6_Vqf32_vadd_VsfVsf(v[1], z), Q6_Vqf32_vadd_VsfVsf(v[0], z))))"};
                     if (WI - i < LANES) o = Q6_V_vmux_QVV(Q6_Q_vsetq_R((WI - i) * E), o, none);
                     *(UV*)(row[c] + (PL + i) * E) = o;
                   }
                 }
                 for (int ox = 0; ox < WO; ox += LANES) {
                   V v[32], t[32];
                   for (int i = C * KW; i < 32; i++) v[i] = none;
                   for (int dx = 0; dx < KW; dx++) for (int c = 0; c < C; c++) {
                     const unsigned char* x = row[c] + (ox * SW + dx * DW) * E;
                     v[dx * C + c] = SW == 1 ? *(const UV*)x : Q6_V_lo_W(Q6_W_vdeal_VVR(*(const UV*)(x + 128), *(const UV*)x, -E));
                   }
                   for (int g = 0; g < 4; g++) turn8(v + g, 4, t + g * 8, 1);
                   for (int m = 0; m < 8; m++) turn4(t + m, 8, v + m * 4, 1);
                   unsigned char* y = a0 + ((size_t)u * WO + ox) * 32 * E;
                   for (int i = 0; i < 32 && ox + i * PXV < WO; i++) {
                     const int n = WO - ox - i * PXV;
                     if (n >= PXV) ((UV*)y)[i] = v[i]; else memcpy(y + i * 128, v + i, n * 32 * E);
                   }
                 }
               C
      [nm, y, at.merge(kw: 1, sw: 1, dw: 1, pl: 0)]
    end

    # A convolution whose windows lie side by side (a transformer's patches): the taps of a window as the channels (c * kh * kw + dy * kw + dx)
    # of a pixel, so that a 1x1 kernel is left. float32 [N, C, H, W] -> that map; units of an output row
    def self.patches?(x, at) = at[:kh] * at[:kw] > 1 && [at[:sh], at[:sw], at[:dh], at[:dw], at[:pt], at[:pl]] == [at[:kh], at[:kw], 1, 1, 0, 0]

    def self.patches(x, ho, wo, at, quant = nil)
      y = Geom.new(x.c * at[:kh] * at[:kw], ho, wo, x.n, !quant.nil?)
      px = quant ? 4 : 2
      nm = hvx("nx_#{"q8" if quant}patches_#{x}_k#{at[:kh]}x#{at[:kw]}", { C: x.c, HI: x.h, WI: x.w, HO: ho, WO: wo, KH: at[:kh], KW: at[:kw], TAPS: y.c, CB: y.cb, P: y.p }, quant ? OnnxDSPConv8.to_words(*quant) : "",
               [y.bytes, x.c * x.pixels * 4], ["unsigned char", "float"], x.n * ho, y.c * y.pixels, <<~C)
                 const float* from = a1 + ((size_t)(u / HO) * C * HI + u % HO * KH) * WI;
                 float x[#{px}][CB * 32] __attribute__((aligned(128)));
                 const V z = Q6_V_vzero(); (void)z;
                 memset(x, 0, sizeof x);
                 for (int c = 0; c < C; c++) fetch(from + (size_t)c * HI * WI, WI * 4, KH);
                 for (int ox = 0; ox < WO; ox += #{px}) {
                   const int n = WO - ox < #{px} ? WO - ox : #{px};
                   for (int i = 0; i < n; i++) for (int c = 0; c < C; c++) for (int dy = 0; dy < KH; dy++)
                     memcpy(x[i] + (c * KH + dy) * KW, from + ((size_t)c * HI + dy) * WI + (ox + i) * KW, KW * 4);
                   for (int cb = 0; cb < CB; cb++) {
                     unsigned char* y = a0 + ((size_t)cb * P + (size_t)u * WO + ox) * #{64 / (px / 2)};
                     #{if quant then "V v[4]; for (int i = 0; i < 4; i++) v[i] = ((const V*)x[i])[cb];
const V o = bytes(v);"
                       else "const V o = Q6_Vh_vdeal_Vh(Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(Q6_Vqf32_vadd_VsfVsf(((const V*)x[1])[cb], z), Q6_Vqf32_vadd_VsfVsf(((const V*)x[0])[cb], z))));" end}
                     if (n == #{px}) *(UV*)y = o; else memcpy(y, &o, n * #{64 / (px / 2)});
                   }
                 }
               C
      [nm, y, { kh: 1, kw: 1, sh: 1, sw: 1, dh: 1, dw: 1, pt: 0, pl: 0 }]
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
      hvx("nx_px_ew_#{g}", { NV: n }, "", [g.bytes] * (add ? 3 : 2), ["unsigned char"] * 3, (n + 255) / 256, n * 64, <<~C, shares: add ? [1, 2] : [1])
        const int end = (u + 1) * 256 < NV ? (u + 1) * 256 : NV;
        for (int i = u * 256; i < end; i++) {
          V v = ((const V*)a1)[i];
          #{"v = add_hf(v, ((const V*)a2)[i]);" if add}
          #{"v = Q6_Vh_vmin_VhVh(Q6_Vh_vmax_VhVh(v, Q6_V_vzero()), Q6_Vh_vsplat_R(#{top}));" if top}
          ((V*)a0)[i] = v;
        }
      C
    end

    # a depthwise convolution [+ add] [clamped]: parameters as conv()'s; units of an output row of a channel block.
    # Two rows of the window side by side, a pixel a vector: a dot product (Vsf_vdmpyacc) then takes two taps of a pixel's 32 channels.
    # mean: an average pool instead (parameters out, x), over the window's pixels inside the map, or :padded, the padding too
    def self.depthwise(x, y, at, add: false, top: nil, mean: nil)
      taps = at[:kh] * at[:kw]
      pairs = (at[:kh] + 1) / 2
      sizes = [y.bytes, x.bytes] + (mean ? [] : [y.cb * pairs * at[:kw] * 128, y.cb * 128]) + (add ? [y.bytes] : [])
      # pixels of a row that are read: from PL on the map's, zeros before and after them
      width = [(y.w + 3) * at[:sw] + (at[:kw] - 1) * at[:dw] + 1, at[:pl] + x.w + 1].max # (a pair of pixels past an odd map)
      hvx("nx_px_#{mean ? "avg" : "dw"}_#{x}_k#{at[:kh]}x#{at[:kw]}",
          { HI: x.h, WI: x.w, PI: x.p, IMAGES: x.n, HO: y.h, WO: y.w, PO: y.p, KH: at[:kh], KW: at[:kw], SH: at[:sh], SW: at[:sw], DH: at[:dh], DW: at[:dw],
            PT: at[:pt], PL: at[:pl], PAIRS: pairs, WIDTH: width, Y0: mean == :padded ? -at[:pt] : 0, Y1: x.h + (mean == :padded ? at[:pb] : 0),
            X0: mean == :padded ? -at[:pl] : 0, X1: x.w + (mean == :padded ? at[:pr] : 0) }, <<~'C', sizes, ["unsigned char"] * 5, y.cb * y.n * y.h, y.cb * y.pixels * taps * 32, <<~D, shares: add ? [sizes.size - 1] : [], ieee: true)
              /* two pixels' floats: a V68's vcvt puts its first operand in the even lanes, unlike the qfloat conversion */
              INL V narrow(V a, V b) { return Q6_Vh_vdeal_Vh(Q6_Vhf_vcvt_VsfVsf(a, b)); }
              INL int inside(int from, int k, int d, int lo, int hi) { int n = 0; for (int i = 0; i < k; i++) n += from + i * d >= lo && from + i * d < hi; return n; }
              INL V share(int taps) { union { float f; int i; } c = {1.0f / (float)(taps ? taps : 1)}; return Q6_V_vsplat_R(c.i); }
            C
              const int cb = u / (IMAGES * HO), im = u / HO % IMAGES, oy = u % HO;
              const unsigned char *x = a1 + ((size_t)cb * PI + (size_t)im * HI * WI) * 64;
              { const int next = (oy + 1) * SH + (KH - 1) * DH - PT; if (next > 0 && next < HI) fetch(x + (size_t)next * WI * 64, WI * 64, SH); }
              const V zero = Q6_V_vzero(), top = Q6_Vh_vsplat_R(#{top || 0});
              V spill[PAIRS][WIDTH], (*z)[WIDTH] = (V(*)[WIDTH])g_scratch(core, sizeof spill); /* (the L2 was half of the time) */
              if (!z) z = spill;
              for (int k = 0; k < PAIRS; k++) {
                const int ya = oy * SH + 2 * k * DH - PT, yb = ya + DH;
                const int ha = ya >= 0 && ya < HI, hb = 2 * k + 1 < KH && yb >= 0 && yb < HI;
                const UV *ra = (const UV*)(x + (size_t)(ha ? ya : 0) * WI * 64), *rb = (const UV*)(x + (size_t)(hb ? yb : 0) * WI * 64);
                for (int i = 0; i < PL; i++) z[k][i] = zero;
                V* restrict to = z[k] + PL; /* (a loop for each case: a branch a pixel took three times the packets) */
                #define PAIR(a, b) for (int i = 0; i < (WI + 1) / 2; i++) { const W2 w = Q6_W_vshuff_VVR(b, a, -2); to[2 * i] = Q6_V_lo_W(w); to[2 * i + 1] = Q6_V_hi_W(w); }
                if (ha && hb) PAIR(ra[i], rb[i]) else if (ha) PAIR(ra[i], zero) else if (hb) PAIR(zero, rb[i]) else PAIR(zero, zero)
                for (int i = PL + WI; i < WIDTH; i++) z[k][i] = zero;
              }
              #{mean ? "const V one = Q6_Vh_vsplat_R(0x3C00), b = zero; const int across = inside(oy * SH - PT, KH, DH, Y0, Y1);" : "const V *w = (const V*)a2 + cb * PAIRS * KW, b = ((const V*)a3)[cb];"}
              for (int ox = 0; ox < WO; ox += 4) {
                V p = b, q = b, r = b, s = b;
                #pragma clang loop unroll(full)
                for (int k = 0; k < PAIRS; k++)
                  #pragma clang loop unroll(full)
                  for (int dx = 0; dx < KW; dx++) {
                    const V *v = z[k] + ox * SW + dx * DW, m = #{mean ? "one" : "w[k * KW + dx]"};
                    p = Q6_Vsf_vdmpyacc_VsfVhfVhf(p, v[0], m); q = Q6_Vsf_vdmpyacc_VsfVhfVhf(q, v[SW], m);
                    r = Q6_Vsf_vdmpyacc_VsfVhfVhf(r, v[2 * SW], m); s = Q6_Vsf_vdmpyacc_VsfVhfVhf(s, v[3 * SW], m);
                  }
                #{"#define MEAN(v, k) v = Q6_Vsf_equals_Vqf32(Q6_Vqf32_vmpy_VsfVsf(v, share(across * inside((ox + k) * SW - PL, KW, DW, X0, X1))))
                MEAN(p, 0); MEAN(q, 1); MEAN(r, 2); MEAN(s, 3);" if mean}
                const size_t at = ((size_t)cb * PO + ((size_t)im * HO + oy) * WO + ox) * 64;
                #define END(o, i) do { V e = o; \\
                  #{"e = add_hf(e, ((const UV*)(a4 + at))[i]);" if add} \\
                  #{"e = Q6_Vh_vmin_VhVh(Q6_Vh_vmax_VhVh(e, zero), top);" if top} \\
                  if (ox + 2 * i + 1 < WO) ((UV*)(a0 + at))[i] = e; else if (ox + 2 * i < WO) memcpy(a0 + at + i * 128, &e, 64); } while (0)
                END(narrow(p, q), 0); END(narrow(r, s), 1);
              }
              (void)zero; (void)top;
            D
    end

    # [C, 1, kh, kw] float32 -> [channel block][two rows][column] vectors of fp16: a channel's two weights side by side
    def self.pack_depthwise(data, c, kh, kw)
      bits = f16(data)
      (0...c).step(32).flat_map do |c0|
        (0...(kh + 1) / 2).to_a.product((0...kw).to_a).map do |k, dx|
          (0...32).flat_map { |i| [0, 1].map { |r| c0 + i < c && 2 * k + r < kh ? bits[((c0 + i) * kh + 2 * k + r) * kw + dx] : 0 } }.pack("v*")
        end
      end.join
    end

    # the largest of a window's pixels inside the map; units of an output row of a channel block
    def self.max_pool(x, y, at)
      width = [(y.w + 2) * at[:sw] + (at[:kw] - 1) * at[:dw] + 2, at[:pl] + x.w + 2].max
      hvx("nx_px_max_#{x}", { HI: x.h, WI: x.w, PI: x.p, IMAGES: x.n, HO: y.h, WO: y.w, PO: y.p, KH: at[:kh], KW: at[:kw], SH: at[:sh], SW: at[:sw], DH: at[:dh],
                              DW: at[:dw], PT: at[:pt], PL: at[:pl], WIDTH: width }, "", [y.bytes, x.bytes], ["unsigned char"] * 2, y.cb * y.n * y.h, y.cb * y.pixels * at[:kh] * at[:kw] * 32, <<~'D')
        /* the rows' maximum first (row: pixel -PL on, the least number outside the map), then along the row */
        const int cb = u / (IMAGES * HO), im = u / HO % IMAGES, oy = u % HO;
        const unsigned char* x = a1 + ((size_t)cb * PI + (size_t)im * HI * WI) * 64;
        const V least = Q6_Vh_vsplat_R(0xFBFF);
        V spill[(WIDTH + 1) / 2 + 1], *rows = (V*)g_scratch(core, sizeof spill);
        if (!rows) rows = spill;
        for (int i = 0; i < (WIDTH + 1) / 2 + 1; i++) rows[i] = least;
        unsigned char* row = (unsigned char*)rows;
        { const int next = (oy + 1) * SH + (KH - 1) * DH - PT - SH + 1; if (oy + 1 < HO && next > 0 && next < HI) fetch(x + (size_t)next * WI * 64, WI * 64, SH); }
        for (int dy = 0; dy < KH; dy++) {
          const int iy = oy * SH + dy * DH - PT;
          if (iy < 0 || iy >= HI) continue;
          const UV* r = (const UV*)(x + (size_t)iy * WI * 64);
          UV* to = (UV*)(row + PL * 64);
          for (int i = 0; i < WI / 2; i++) to[i] = Q6_Vhf_vmax_VhfVhf(to[i], r[i]);
          if (WI % 2) to[WI / 2] = Q6_Vhf_vmax_VhfVhf(to[WI / 2], halves(r[WI / 2], least));
        }
        for (int ox = 0; ox < WO; ox += 2) { /* m: the first pixel's window beside its right neighbour's, n: the second's */
          V m = least, n = least;
          for (int dx = 0; dx < KW; dx++) {
            const unsigned char* at = row + (ox * SW + dx * DW) * 64;
            m = Q6_Vhf_vmax_VhfVhf(m, *(const UV*)at);
            if (SW > 1) n = Q6_Vhf_vmax_VhfVhf(n, *(const UV*)(at + SW * 64));
          }
          if (SW > 1) m = halves(m, n);
          unsigned char* y = a0 + ((size_t)cb * PO + ((size_t)im * HO + oy) * WO + ox) * 64;
          if (ox + 1 < WO) *(UV*)y = m; else memcpy(y, &m, 64);
        }
      D
    end

    # the mean over each image's pixels: px16 of one pixel an image
    def self.mean(x)
      y = Geom.new(x.c, 1, 1, x.n)
      hvx("nx_px_mean_#{x}", { HW: x.h * x.w, PI: x.p, PO: y.p, IMAGES: x.n }, "", [y.bytes, x.bytes], ["unsigned char"] * 2, x.cb * x.n, x.cb * x.p * 32, <<~C, ieee: true)
        const UV* x = (const UV*)(a1 + ((size_t)(u / IMAGES) * PI + (size_t)(u % IMAGES) * HW) * 64);
        const V one = Q6_Vh_vsplat_R(0x3C00);
        /* a channel's numbers in two pixels, two pixels on, side by side: a float32 sum a channel */
        V s0 = Q6_V_vzero(), s1 = s0, s2 = s0, s3 = s0;
        #define SUM(s, t, a, b) { const W2 w = Q6_W_vshuff_VVR(b, a, -2); s = Q6_Vsf_vdmpyacc_VsfVhfVhf(s, Q6_V_lo_W(w), one); t = Q6_Vsf_vdmpyacc_VsfVhfVhf(t, Q6_V_hi_W(w), one); }
        const int n = HW / 2;
        int i = 0;
        for (; i + 3 < n; i += 4) { SUM(s0, s1, x[i], x[i + 1]) SUM(s2, s3, x[i + 2], x[i + 3]) }
        for (; i < n; i++) SUM(s0, s1, x[i], Q6_V_vzero())
        if (HW % 2) SUM(s0, s1, Q6_V_vand_VV(x[n], low_half()), Q6_V_vzero())
        union { float f; int i; } c = {#{OPS.fmt(1.0 / (x.h * x.w))}};
        const V k = Q6_V_vsplat_R(c.i);
        const V p = Q6_Vqf32_vadd_Vqf32Vqf32(Q6_Vqf32_vadd_VsfVsf(s0, s1), Q6_Vqf32_vadd_VsfVsf(s2, s3)); /* channel i in lane i */
        const V o = Q6_Vh_vdeal_Vh(Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(Q6_V_vzero(), Q6_Vqf32_vmpy_VsfVsf(Q6_Vsf_equals_Vqf32(p), k))));
        memcpy(a0 + ((size_t)(u / IMAGES) * PO + u % IMAGES) * 64, &o, 64);
      C
    end
  end
end
