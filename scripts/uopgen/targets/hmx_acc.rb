# frozen_string_literal: true
# Hexagon V69 HMX_ACC VTCM tile-cache planner and accumulator-resident C helpers in Ruby.
#
# Ports _HMX_AO/_HMX_CA/_HMX_CB, _hmx_stride, and _HMX_ACC_HELPERS from
# onnxsim/tinygrad (tinygrad/runtime/ops_dsp.py).
module UopGen
  module HMXAcc
    class Error < StandardError; end

    TILE_BYTES = 2048
    WINDOW_SLOTS = 128 # 256 KB / 2 KB

    # Computes VTCM tile-cache geometry for a given VTCM allocation in KB.
    def self.vtcm_layout(vtcm_kb: 256)
      raise Error, "vtcm_kb must be >= 256 and a multiple of 256" if vtcm_kb < 256 || (vtcm_kb % 256) != 0

      if vtcm_kb > 256
        ao = 65_536
        ca = ((vtcm_kb / 2 - 32 - 128) / 128) * 128
        cb = 128
      else
        ao = 16_384
        ca = 76
        cb = 40
      end
      { vtcm_kb: vtcm_kb, ao: ao, ca: ca, cb: cb }
    end

    # Slots per K panel so no <= 32-tile load pair crosses a 256 KB VTCM window.
    def self.panel_stride(kt, vtcm_kb: 256)
      raise Error, "kt must be positive" unless kt > 0
      return kt if vtcm_kb <= 256

      if kt <= 32
        1 << (kt - 1).bit_length
      else
        (kt + 31) & ~31
      end
    end

    # Plans resident A/B tile caching in VTCM for an (m_tiles x k_tiles) @ (k_tiles x n_tiles) GEMM.
    def self.plan_panel_cache(m_tiles:, n_tiles:, k_tiles:, vtcm_kb: 256)
      lay = vtcm_layout(vtcm_kb: vtcm_kb)
      stride = panel_stride(k_tiles, vtcm_kb: vtcm_kb)
      a_need = m_tiles * stride
      b_need = n_tiles * stride
      {
        vtcm_kb: vtcm_kb,
        ao: lay[:ao],
        ca: lay[:ca],
        cb: lay[:cb],
        panel_stride: stride,
        a_resident: a_need <= lay[:ca],
        b_resident: b_need <= lay[:cb],
        a_slots_used: [a_need, lay[:ca]].min,
        b_slots_used: [b_need, lay[:cb]].min
      }
    end

    def self.emit_acc_helpers_c(vtcm_kb: 256)
      lay = vtcm_layout(vtcm_kb: vtcm_kb)
      <<~C
        #pragma clang diagnostic ignored "-Wunused-function"
        #pragma clang diagnostic ignored "-Wunused-variable"
        #ifndef HMX_IDX
        #define HMX_IDX(i, j) (64 * ((i) / 2) + 2 * (j) + ((i) % 2))
        #endif
        #define __HMX_AO #{lay[:ao]}
        #define __HMX_CA #{lay[:ca]}
        #define __HMX_CB #{lay[:cb]}
        #ifdef HMX_REF
        static inline double __hmx_h2d(unsigned short h) {
          int e = (h >> 10) & 31, f = h & 1023; double v = e ? (double)(f | 1024) : (double)f;
          for (int i = 0; i < (e ? e : 1); i++) v *= 2.0;
          v /= 33554432.0;
          return (h & 0x8000) ? -v : v;
        }
        static inline unsigned short __hmx_d2h(double x) {
          unsigned short sgn = x < 0 ? 0x8000 : 0; if (x < 0) x = -x;
          if (x >= 65520.0) return sgn | 0x7c00;
          int e = 15; double m = x;
          if (m >= 2.0) { while (m >= 2.0 && e < 30) { m /= 2.0; e++; } } else { while (m < 1.0 && e > 1) { m *= 2.0; e--; } }
          if (m < 1.0) e = 0;
          double q = m * 1024.0; long r = (long)q; double fr = q - (double)r;
          if (fr > 0.5 || (fr == 0.5 && (r & 1))) r++;
          if (e == 0) return sgn | (unsigned short)r;
          if (r == 2048) { r = 1024; e++; if (e >= 31) return sgn | 0x7c00; }
          return sgn | (unsigned short)((e << 10) | (r - 1024));
        }
        static inline void __hmx_pack2(unsigned short* dst, const unsigned short* r0, const unsigned short* r1) {
          for (int j = 0; j < 32; j++) { dst[2 * j] = r0[j]; dst[2 * j + 1] = r1[j]; }
        }
        static inline void __hmx_out2(unsigned short* d0, unsigned short* d1, const unsigned short* o) {
          for (int j = 0; j < 32; j++) { d0[j] = o[2 * j]; d1[j] = o[2 * j + 1]; }
        }
        static unsigned short __hmx_ro[1024] __attribute__((aligned(128)));
        static unsigned short __hmx_rca[__HMX_CA + __HMX_CB][1024] __attribute__((aligned(128)));
        static double __hmx_racc[1024];
        static inline unsigned short* __hmx_ca(int i) { return __hmx_rca[i]; }
        static inline unsigned short* __hmx_cb(int i) { return __hmx_rca[__HMX_CA + i]; }
        static inline void __hmx_begin(void) { for (int i = 0; i < 1024; i++) __hmx_racc[i] = 0.0; }
        static inline void __hmx_mac(const unsigned short* A, const unsigned short* B) {
          for (int m = 0; m < 32; m++) for (int n = 0; n < 32; n++) {
            double s = 0.0;
            for (int k = 0; k < 32; k++) s += __hmx_h2d(A[HMX_IDX(m, k)]) * __hmx_h2d(B[HMX_IDX(k, n)]);
            __hmx_racc[HMX_IDX(m, n)] += s;
          }
        }
        static inline void __hmx_mac_span(const unsigned short* a, const unsigned short* b, int kt) {
          for (int k = 0; k < kt; k++) __hmx_mac(a + 1024 * k, b + 1024 * k);
        }
        static inline unsigned short* __hmx_store(void) {
          for (int i = 0; i < 1024; i++) { __hmx_ro[i] = __hmx_d2h(__hmx_racc[i]); __hmx_racc[i] = 0.0; }
          return __hmx_ro;
        }
        #else
        extern unsigned char* __hmx_vtcm;
        extern unsigned int __hmx_gen;
        static inline unsigned short* __hmx_ca(int i) { return (unsigned short*)(__hmx_vtcm + __HMX_AO + 2048 * i); }
        static inline unsigned short* __hmx_cb(int i) { return (unsigned short*)(__hmx_vtcm + __HMX_AO + 2048 * (__HMX_CA + i)); }
        static inline void __hmx_begin(void) {
          static unsigned int init = 0;
          if (init != __hmx_gen) {
            for (int j = 0; j < 64; j++) ((unsigned int*)(__hmx_vtcm + 10240))[j] = 0;
            __asm__ volatile("bias = mxmem(%0)" :: "r"(__hmx_vtcm + 10240) : "memory");
            __asm__ volatile("mxmem(%0,%1):after.hf = acc" :: "r"(__hmx_vtcm + 8192), "r"(0) : "memory");
            init = __hmx_gen;
          }
        }
        static inline void __hmx_mac_span(const unsigned short* a, const unsigned short* b, int kt) {
          for (int k0 = 0; k0 < kt; k0 += 32) {
            int n = kt - k0 < 32 ? kt - k0 : 32;
            __asm__ volatile("{ activation.hf = mxmem(%0,%1):deep\\n weight.hf = mxmem(%2,%3) }" :: "r"(a + 1024 * k0), "r"(n * 2048 - 1),
                             "r"(b + 1024 * k0), "r"(n * 2048 - 1) : "memory");
          }
        }
        static inline unsigned short* __hmx_store(void) {
          __asm__ volatile("mxmem(%0,%1):after.hf = acc" :: "r"(__hmx_vtcm + 8192), "r"(0) : "memory");
          return (unsigned short*)(__hmx_vtcm + 8192);
        }
        #endif
      C
    end
  end
end
