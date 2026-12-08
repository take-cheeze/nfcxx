# The HVX target of scripts/uopgen: each vector form the Hexagon renderer emits, as data (docs/notes/npu-formalization.md, "Plan").
#
# A form is one UOp op at given dtypes (`op`, `out`, `ins`), the C it is rendered as (`c`: %0, %1, %2 are the operands' vector
# expressions, in order), and its meaning on one lane (`sem`, in Ruby). Lanes hold int32 values; a bool is a mask lane, -1 for true and 0
# for false. render.rb looks the forms up here: a node whose op and dtypes have no form keeps its loop nest scalar.
#
# `sem` is checked twice (tests/uop/test_hexagon.cpp, target_forms; `uopgen.rb --describe-target=hexagon` writes the cases):
#   - against the interpreter (evaluate_array), which defines what the op means;
#   - against the compiled C, on the host and under qemu-hexagon, which is what runs.
# So a new form is a line here, and a wrong `c` or a wrong `sem` fails a test before any program uses it.
module UopGen
  module HVX
    Form = Struct.new(:op, :out, :ins, :c, :sem)

    WRAP = ->(x) { ((x + 2**31) % 2**32) - 2**31 }
    MASK = ->(b) { b ? -1 : 0 }
    I = "int32"
    B = "bool"

    FORMS = [
      Form.new("ADD", I, [I, I], "nfc_vadd(%0, %1)", ->(a, b) { WRAP[a + b] }),
      Form.new("SUB", I, [I, I], "nfc_vsub(%0, %1)", ->(a, b) { WRAP[a - b] }),
      Form.new("MUL", I, [I, I], "nfc_vmul(%0, %1)", ->(a, b) { WRAP[a * b] }),
      Form.new("MAX", I, [I, I], "nfc_vmax(%0, %1)", ->(a, b) { [a, b].max }),
      Form.new("NEG", I, [I], "nfc_vneg(%0)", ->(a) { WRAP[-a] }),
      Form.new("AND", I, [I, I], "(%0 & %1)", ->(a, b) { a & b }),
      Form.new("OR", I, [I, I], "(%0 | %1)", ->(a, b) { a | b }),
      Form.new("XOR", I, [I, I], "(%0 ^ %1)", ->(a, b) { a ^ b }),
      Form.new("WHERE", I, [B, I, I], "nfc_vsel(%0, %1, %2)", ->(c, a, b) { c.zero? ? b : a }),
      Form.new("CAST", I, [I], "%0", ->(a) { a }),
      Form.new("CAST", I, [B], "nfc_vneg(%0)", ->(m) { -m }),   # -1/0 -> 1/0
      Form.new("CMPLT", B, [I, I], "nfc_vlt(%0, %1)", ->(a, b) { MASK[a < b] }),
      Form.new("CMPNE", B, [I, I], "nfc_vne(%0, %1)", ->(a, b) { MASK[a != b] }),
      Form.new("AND", B, [B, B], "(%0 & %1)", ->(a, b) { a & b }),
      Form.new("OR", B, [B, B], "(%0 | %1)", ->(a, b) { a | b }),
      Form.new("XOR", B, [B, B], "(%0 ^ %1)", ->(a, b) { a ^ b }),
      Form.new("WHERE", B, [B, B, B], "nfc_vsel(%0, %1, %2)", ->(c, a, b) { c.zero? ? b : a }),
      Form.new("CAST", B, [I], "nfc_vne(%0, nfc_vsplat(0))", ->(a) { MASK[a != 0] }),
    ].freeze

    def self.form(op, out, ins) = FORMS.find { |f| f.op == op && f.out == out && f.ins == ins }

    # The C of form f with the operands' expressions.
    def self.render(f, args) = f.c.gsub(/%(\d)/) { args[Regexp.last_match(1).to_i] }

    # The definitions the forms call (and the loads, stores and splats render.rb emits around them).
    PRELUDE = <<~'C'
      typedef int32_t nfc_vi32 __attribute__((vector_size(128)));
      typedef uint32_t nfc_vu32 __attribute__((vector_size(128)));
      static inline nfc_vi32 nfc_vld(const int32_t* p) { nfc_vi32 v; __builtin_memcpy(&v, p, sizeof v); return v; }
      static inline void nfc_vst(int32_t* p, nfc_vi32 v) { __builtin_memcpy(p, &v, sizeof v); }
      static inline nfc_vi32 nfc_vsplat(int32_t x) { nfc_vi32 v = {0}; return v + x; }
      static inline nfc_vi32 nfc_vadd(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)((nfc_vu32)a + (nfc_vu32)b); }
      static inline nfc_vi32 nfc_vsub(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)((nfc_vu32)a - (nfc_vu32)b); }
      static inline nfc_vi32 nfc_vmul(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)((nfc_vu32)a * (nfc_vu32)b); }
      static inline nfc_vi32 nfc_vneg(nfc_vi32 a) { return (nfc_vi32)(-(nfc_vu32)a); }
      static inline nfc_vi32 nfc_vsel(nfc_vi32 m, nfc_vi32 a, nfc_vi32 b) { return (a & m) | (b & ~m); }
      static inline nfc_vi32 nfc_vlt(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)(a < b); }
      static inline nfc_vi32 nfc_vne(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)(a != b); }
      #if defined(__HVX__) && __HVX_LENGTH__ == 128
      static inline nfc_vi32 nfc_vmax(nfc_vi32 a, nfc_vi32 b) { return __builtin_HEXAGON_V6_vmaxw_128B(a, b); }
      #else
      static inline nfc_vi32 nfc_vmax(nfc_vi32 a, nfc_vi32 b) { return nfc_vsel(nfc_vlt(b, a), a, b); }
      #endif
    C

    # l2fetch (render.rb's prefetch option): a 2-D block of `rows` lines of 128 bytes. A hint: it changes no value, and it is a no-op off
    # Hexagon and under qemu (which has no cache).
    PREFETCH = <<~'C'
      #if defined(__hexagon__)
      static inline void nfc_l2fetch(const void* p, uint32_t bytes) {
        uint32_t rows = (bytes + 127) / 128;
        if (rows > 65535) rows = 65535;
        __builtin_HEXAGON_Y5_l2fetch((void*)p, (long long)(((unsigned long long)128 << 32) | ((unsigned long long)128 << 16) | rows));
      }
      #else
      static inline void nfc_l2fetch(const void* p, uint32_t bytes) { (void)p; (void)bytes; }
      #endif
    C

    # Transfer/compute overlap (render.rb --overlap=dma): a copy started now and waited for later. Here the copy happens at the start
    # and the wait does nothing, so a program computes the same values everywhere; the overlap itself needs the user DMA engine
    # (dmstart / dmwait, v68+) and VTCM on a device.
    DMA = <<~'C'
      static inline void nfc_dma_start(void* dst, const void* src, uint32_t bytes) {
        uint8_t* d = (uint8_t*)dst;
        const uint8_t* s = (const uint8_t*)src;
        uint32_t k = 0;
        for (; k + 128 <= bytes; k += 128) nfc_vst((int32_t*)(d + k), nfc_vld((const int32_t*)(s + k)));   /* dst is 128-byte aligned */
        for (; k < bytes; k++) d[k] = s[k];
      }
      static inline void nfc_dma_wait(void) {}
    C

    # Aligned vector loads and stores (render.rb --overlap=dma, aligned_loads): p is 128-byte aligned, so clang emits one vmem
    # instead of two and a valign (a load), or vmem instead of vmemu (a store). On Hexagon only: the host's buffers (CModule) are not
    # 128-byte aligned, and there they are nfc_vld and nfc_vst.
    ALIGNED = <<~'C'
      #if defined(__hexagon__)
      static inline nfc_vi32 nfc_vlda(const int32_t* p) { nfc_vi32 v; __builtin_memcpy(&v, __builtin_assume_aligned(p, 128), sizeof v); return v; }
      static inline void nfc_vsta(int32_t* p, nfc_vi32 v) { __builtin_memcpy(__builtin_assume_aligned(p, 128), &v, sizeof v); }
      #else
      static inline nfc_vi32 nfc_vlda(const int32_t* p) { return nfc_vld(p); }
      static inline void nfc_vsta(int32_t* p, nfc_vi32 v) { nfc_vst(p, v); }
      #endif
    C

    # The VTCM a program stages operands in (render.rb --vtcm, stage_plan): the caller's, given before nfcuop_run, 128-byte aligned (a
    # device gets it from HAP_compute_res). Without it, or with less than a kernel needs, that kernel reads its operands where they
    # are. NFC_VTCM_TEST (the tests, on the host and under qemu, where there is no VTCM) binds a static array of the size needed when
    # nothing is bound.
    def self.vtcm(need)
      <<~C
        static uint8_t* nfc_vtcm;
        static uint32_t nfc_vtcm_bytes;
        #define NFC_VTCM_NEED #{need}   /* the most VTCM bytes one kernel stages */
        void nfcuop_set_vtcm(void* base, uint32_t bytes) { nfc_vtcm = (uint8_t*)base; nfc_vtcm_bytes = base ? bytes : 0; }
        #if defined(NFC_VTCM_TEST)
        static uint8_t nfc_vtcm_test[NFC_VTCM_NEED] __attribute__((aligned(128)));   /* bound at the top of nfcuop_run */
        #endif
      C
    end

    # The same two calls on Hexagon's user DMA engine (render.rb --dma=udma, v68+): nfc_dma_start fills a type-0 (linear) descriptor
    # in a static ring and hands it to the engine (dmstart for the first, dmlink to the previous one after that); nfc_dma_wait is
    # dmwait, which returns when every descriptor handed over is done. The call sites, and so the schedule, are the shim's: the copy of
    # iteration i + 1 is started after the wait for i and runs while i computes.
    #
    # The descriptor (Hexagon v68 user DMA; the same layout in TVM's src/runtime/hexagon/hexagon_user_dma_descriptors.h and in llama.cpp's
    # ggml-hexagon/htp/hex-dma.h): 4 words, 16-byte aligned at least (32 here, a type-1 descriptor's size).
    #   word 0  next descriptor (bits 31:4; 0 ends the chain), state (bits 3:0; 0 = ready)
    #   word 1  length (bits 23:0), type (25:24; 0 = linear), dst/src compression (26, 27), dst/src cache bypass (28, 29),
    #           order (30), done (31; the engine sets it)
    #   word 2  source address; word 3  destination address
    # Like llama.cpp, a release(desc):at fence precedes dmstart/dmlink, so the descriptor's stores are visible to the engine.
    #
    # qemu-hexagon 8.2.2 cannot decode dmstart, dmlink, dmpoll or dmwait (it aborts in decode_packet), and the host has no engine. So
    # off Hexagon, and on Hexagon with NFC_UDMA_MODEL defined, the instructions are a model of the engine over the same descriptors:
    # the chain is walked and copied only at the wait, so a read of a copy before its wait sees stale data, and a descriptor reused
    # while still in flight traps. The test runs that under qemu; the instructions themselves need a v68+ device.
    def self.udma(ring)
      <<~C
        #define NFC_UDMA_RING #{ring}   /* > the copies in flight at once (one per streamed buffer of a kernel) */
        typedef struct nfc_udma_desc {
          struct nfc_udma_desc* next;   /* word 0: next | state (pointers are 32-bit on Hexagon) */
          uint32_t ctl;                 /* word 1: length | type << 24 | ... | order << 30 | done << 31 */
          const void* src;              /* word 2 */
          void* dst;                    /* word 3 */
        } __attribute__((aligned(32))) nfc_udma_desc;
        static nfc_udma_desc nfc_udma_ring[NFC_UDMA_RING];
        static uint32_t nfc_udma_n;              /* descriptors filled so far */
        static nfc_udma_desc* nfc_udma_tail;     /* the last one handed to the engine; 0 before the first */
        #define NFC_UDMA_LINEAR (0u << 24)
        #define NFC_UDMA_ORDER (1u << 30)
        #define NFC_UDMA_DONE (1u << 31)
        #if defined(__hexagon__) && !defined(NFC_UDMA_MODEL)
        #if __HEXAGON_ARCH__ < 68
        #error "--dma=udma needs -mv68 or later (dmstart, dmlink, dmwait)"
        #endif
        static inline void nfc_udma_go(nfc_udma_desc* tail, nfc_udma_desc* d) {
          if (tail) __asm__ volatile("release(%0):at\\n\\tdmlink(%1, %0)" : : "r"(d), "r"(tail) : "memory");
          else __asm__ volatile("release(%0):at\\n\\tdmstart(%0)" : : "r"(d) : "memory");
        }
        static inline void nfc_dma_wait(void) {
          uint32_t dm0;
          __asm__ volatile("%0 = dmwait" : "=r"(dm0) : : "memory");
          if ((dm0 & 3) == 2) __builtin_trap();   /* DM0 status: 0 idle, 1 run, 2 error */
        }
        static inline void nfc_udma_check(const nfc_udma_desc* d) { (void)d; }
        #else
        static nfc_udma_desc* nfc_udma_head;     /* model: the first descriptor not yet copied */
        static inline void nfc_udma_go(nfc_udma_desc* tail, nfc_udma_desc* d) {
          if (tail) tail->next = d;              /* what dmlink does to the tail */
          if (!nfc_udma_head) nfc_udma_head = d;
        }
        static inline void nfc_dma_wait(void) {
          for (nfc_udma_desc* d = nfc_udma_head; d; d = d->next) {
            if ((d->ctl & ~0x00ffffffu) != (NFC_UDMA_LINEAR | NFC_UDMA_ORDER)) __builtin_trap();
            uint8_t* dst = (uint8_t*)d->dst;
            const uint8_t* src = (const uint8_t*)d->src;
            for (uint32_t k = 0; k < (d->ctl & 0x00ffffffu); k++) dst[k] = src[k];
            d->ctl |= NFC_UDMA_DONE;
          }
          nfc_udma_head = 0;
        }
        /* a descriptor is reused only once done (the ring is large enough) */
        static inline void nfc_udma_check(const nfc_udma_desc* d) { if (d->ctl && !(d->ctl & NFC_UDMA_DONE)) __builtin_trap(); }
        #endif
        static inline void nfc_dma_start(void* dst, const void* src, uint32_t bytes) {
          nfc_udma_desc* d = &nfc_udma_ring[nfc_udma_n++ % NFC_UDMA_RING];
          nfc_udma_check(d);
          d->next = 0;
          d->ctl = bytes | NFC_UDMA_LINEAR | NFC_UDMA_ORDER;   /* done clear; no bypass: source and copy are cached memory */
          d->src = src;
          d->dst = dst;
          nfc_udma_go(nfc_udma_tail, d);
          nfc_udma_tail = d;
        }
      C
    end

    # int8 matmuls (render.rb, "int8 matmuls in vrmpy"): a word of 4 bytes and the sum of its signed bytes, the packing of 4 rows of B
    # (with 128 added to each byte), and vrmpy(Vu.ub, Rt.b) with accumulation.
    VRMPY = <<~'C'
      static inline int32_t nfc_ld4(const int8_t* p) { int32_t v; __builtin_memcpy(&v, p, 4); return v; }
      /* p is 4-byte aligned: a buffer's start is (the arena, the harness's inputs: 128 bytes) and its offset is a multiple of 4 */
      static inline int32_t nfc_ld4a(const int8_t* p) { int32_t v; __builtin_memcpy(&v, __builtin_assume_aligned(p, 4), 4); return v; }
      /* the sum of the k signed bytes at p (k a multiple of 4; p 4-byte aligned when `aligned`), wrapping. On Hexagon 8 bytes per
         vrmpybsu with accumulation (the signed bytes of the first operand times the unsigned bytes of the second, here ones: two sums
         of 4 bytes, one per word) */
      #if defined(__hexagon__)
      static inline unsigned long long nfc_ldw(const int8_t* p, int aligned) { return (uint32_t)(aligned ? nfc_ld4a(p) : nfc_ld4(p)); }
      static inline uint32_t nfc_asum(const int8_t* p, int32_t k, int aligned) {
        const long long ones = 0x0101010101010101LL;
        long long s = 0;
        int32_t r = 0;
        for (; r + 8 <= k; r += 8) s = __builtin_HEXAGON_M5_vrmacbsu(s, (long long)(nfc_ldw(p + r + 4, aligned) << 32 | nfc_ldw(p + r, aligned)), ones);
        if (r < k) s = __builtin_HEXAGON_M5_vrmacbsu(s, (long long)nfc_ldw(p + r, aligned), ones);
        return (uint32_t)s + (uint32_t)((unsigned long long)s >> 32);
      }
      #else
      static inline uint32_t nfc_asum(const int8_t* p, int32_t k, int aligned) {
        (void)aligned;
        uint32_t s = 0;
        for (int32_t r = 0; r < k; r++) s += (uint32_t)(int32_t)p[r];
        return s;
      }
      #endif
      /* dst[c * 4 + q] = src[q * stride + c] ^ 0x80 (the signed byte + 128, unsigned) for c < n, q < 4: 4 rows of bytes interleaved.
         With HVX, 128 columns at a time in two rounds of vshuff (bytes of rows 0 and 1, and of 2 and 3; then halfwords of the two
         results); vshuff(u, v, -1) puts v's elements first (checked under qemu-hexagon). */
      #if defined(__HVX__) && __HVX_LENGTH__ == 128
      typedef int32_t nfc_vp32 __attribute__((vector_size(256)));
      static inline void nfc_pack4(uint8_t* dst, const int8_t* src, int32_t stride, int32_t n) {
        const nfc_vi32 flip = nfc_vsplat((int32_t)0x80808080u);
        int32_t c = 0;
        for (; c + 128 <= n; c += 128) {
          nfc_vi32 r0, r1, r2, r3;
          __builtin_memcpy(&r0, src + c, 128);
          __builtin_memcpy(&r1, src + stride + c, 128);
          __builtin_memcpy(&r2, src + 2 * stride + c, 128);
          __builtin_memcpy(&r3, src + 3 * stride + c, 128);
          r0 ^= flip;
          r1 ^= flip;
          r2 ^= flip;
          r3 ^= flip;
          nfc_vp32 p01 = __builtin_HEXAGON_V6_vshuffvdd_128B(r1, r0, -1);
          nfc_vp32 p23 = __builtin_HEXAGON_V6_vshuffvdd_128B(r3, r2, -1);
          nfc_vp32 lo = __builtin_HEXAGON_V6_vshuffvdd_128B(__builtin_HEXAGON_V6_lo_128B(p23), __builtin_HEXAGON_V6_lo_128B(p01), -2);
          nfc_vp32 hi = __builtin_HEXAGON_V6_vshuffvdd_128B(__builtin_HEXAGON_V6_hi_128B(p23), __builtin_HEXAGON_V6_hi_128B(p01), -2);
          __builtin_memcpy(dst + c * 4, &lo, 256);
          __builtin_memcpy(dst + c * 4 + 256, &hi, 256);
        }
        for (; c < n; c++)
          for (int32_t q = 0; q < 4; q++) dst[c * 4 + q] = (uint8_t)src[q * stride + c] ^ 0x80;
      }
      #else
      static inline void nfc_pack4(uint8_t* dst, const int8_t* src, int32_t stride, int32_t n) {
        for (int32_t c = 0; c < n; c++)
          for (int32_t q = 0; q < 4; q++) dst[c * 4 + q] = (uint8_t)src[q * stride + c] ^ 0x80;
      }
      #endif
      /* lane i: acc + sum_q u.ub[4 * i + q] * t.b[q], with t's byte q its bits 8q..8q+7 (checked under qemu-hexagon) */
      #if defined(__HVX__) && __HVX_LENGTH__ == 128
      static inline nfc_vi32 nfc_vrmpybus_acc(nfc_vi32 acc, nfc_vi32 u, int32_t t) { return __builtin_HEXAGON_V6_vrmpybus_acc_128B(acc, u, t); }
      #else
      static inline nfc_vi32 nfc_vrmpybus_acc(nfc_vi32 acc, nfc_vi32 u, int32_t t) {
        uint8_t a[128];
        nfc_vi32 s;
        __builtin_memcpy(a, &u, sizeof a);
        const int32_t t0 = (int8_t)t, t1 = (int8_t)(t >> 8), t2 = (int8_t)(t >> 16), t3 = (int8_t)(t >> 24);
        for (int i = 0; i < 32; i++) s[i] = a[4 * i] * t0 + a[4 * i + 1] * t1 + a[4 * i + 2] * t2 + a[4 * i + 3] * t3;
        return nfc_vadd(acc, s);
      }
      #endif
    C

    EDGES = [0, 1, -1, 2, -2, 31, 32, 33, 0x7fff, 0x8000, -0x8000, 0xffff, 0x10000, 0x7ffffffe, 0x7fffffff, -0x80000000, -0x7fffffff].freeze

    # Operand lanes for the checks: for an int32 operand, the edge values against each other and random values; for a mask, -1 and 0.
    # Returns one array of lanes per operand, `vectors` * 32 lanes each.
    def self.cases(f, vectors: 10, seed: 1)
      rng = Random.new(seed + FORMS.index(f))
      n = vectors * 32
      f.ins.each_with_index.map do |dt, k|
        (0...n).map do |i|
          if dt == B then rng.rand(2).zero? ? 0 : -1
          elsif i < EDGES.size**2 && k < 2 then EDGES[k.zero? ? i / EDGES.size % EDGES.size : i % EDGES.size]
          else rng.rand(2**32) - 2**31
          end
        end
      end
    end
  end
end
