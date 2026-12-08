# frozen_string_literal: true
# Hexagon V69 HMX block primitives, FastRPC runtime header, and u8cm/fp16 VTCM layout planners in Ruby.
#
# Ports hmx_block.h, hmx_runtime.h, and hmx_gemm_u8.h's weight packer & VTCM layout
# planner from onnxsim/tinygrad (test/external/dsp/hand/hmx/).
module UopGen
  module HMXKernels
    class Error < StandardError; end

    HMX_TILE = 32
    HMX_TILE_BYTES = 2048
    HMX_MAX_KTILES = 32
    HMX_MAX_KTILES_I8 = 8
    HMX_U8_ROWS = 64
    HMX_VTCM_WINDOW = 256 * 1024

    def self.emit_hmx_block_h
      <<~'C'
        #ifndef HMX_BLOCK_H
        #define HMX_BLOCK_H
        #include <stddef.h>
        #include <stdint.h>

        #define HMX_TILE 32
        #define HMX_TILE_BYTES 2048
        #define HMX_IDX(i, j) (64 * ((i) / 2) + 2 * (j) + ((i) % 2))
        #define HMX_MAX_KTILES 32
        #define HMX_MAX_KTILES_I8 8

        #ifdef __hexagon__
        static inline void hmx_blk_set_table(const void* t) { __asm__ volatile("bias = mxmem(%0)" ::"r"(t) : "memory"); }
        static inline void hmx_blk_set_table2(const void* t) { __asm__ volatile("bias = mxmem2(%0)" ::"r"(t) : "memory"); }

        static inline void hmx_blk_mac_f16(const void* a, const void* w, int ktiles) {
          const uint8_t *pa = (const uint8_t*)a, *pw = (const uint8_t*)w;
          for (int k0 = 0; k0 < ktiles; k0 += HMX_MAX_KTILES) {
            int n = ktiles - k0 < HMX_MAX_KTILES ? ktiles - k0 : HMX_MAX_KTILES, lim = n * HMX_TILE_BYTES - 1;
            __asm__ volatile("{ activation.hf = mxmem(%0,%1):deep\n weight.hf = mxmem(%2,%3) }" ::"r"(pa + (size_t)k0 * HMX_TILE_BYTES),
                             "r"(lim), "r"(pw + (size_t)k0 * HMX_TILE_BYTES), "r"(lim)
                             : "memory");
          }
        }

        static inline void hmx_blk_mac_u8s8(const void* a, const void* w, int ktiles) {
          const uint8_t *pa = (const uint8_t*)a, *pw = (const uint8_t*)w;
          for (int k0 = 0; k0 < ktiles; k0 += HMX_MAX_KTILES_I8) {
            int n = ktiles - k0 < HMX_MAX_KTILES_I8 ? ktiles - k0 : HMX_MAX_KTILES_I8, lim = n * HMX_TILE_BYTES - 1;
            __asm__ volatile("{ activation.ub = mxmem(%0,%1):deep\n weight.b = mxmem(%2,%3) }" ::"r"(pa + (size_t)k0 * HMX_TILE_BYTES),
                             "r"(lim), "r"(pw + (size_t)k0 * HMX_TILE_BYTES / 2), "r"(lim)
                             : "memory");
          }
        }

        static inline void hmx_blk_mac_u8cm(const uint8_t* a, const uint8_t* w, int ktiles) {
          for (int k = 0; k < ktiles; k++)
            __asm__ volatile("{ activation.ub = mxmem(%0,%1):cm\n weight.b = mxmem(%2,%3) }" ::"r"(a + (size_t)k * 2048), "r"(0x7ff),
                             "r"(w + (size_t)k * 1024), "r"(0x3ff)
                             : "memory");
        }
        static inline void hmx_blk_mac_u8cm_deep(const uint8_t* a, const uint8_t* w, int ktiles) {
          for (int k = 0; k < ktiles; k++)
            __asm__ volatile("{ activation.ub = mxmem(%0,%1):cm\n weight.b = mxmem(%2,%3):deep }" ::"r"(a + (size_t)k * 2048),
                             "r"(0x7ff), "r"(w + (size_t)k * 2048), "r"(0x7ff)
                             : "memory");
        }
        static inline void hmx_blk_store_u8cm(void* c) {
          __asm__ volatile("mxmem(%0,%1):after:cm:sat.ub = acc" ::"r"(c), "r"(0) : "memory");
        }
        static inline void hmx_blk_store_f16(void* c) { __asm__ volatile("mxmem(%0,%1):after.hf = acc" ::"r"(c), "r"(0) : "memory"); }
        static inline void hmx_blk_store_u16(void* c) {
          __asm__ volatile("mxmem(%0,%1):after:sat.uh = acc:2x1" ::"r"(c), "r"(0) : "memory");
        }
        static inline void hmx_blk_store_u8(void* c) { __asm__ volatile("mxmem(%0,%1):after:sat.ub = acc" ::"r"(c), "r"(0) : "memory"); }
        #endif
        #endif
      C
    end

    def self.emit_hmx_runtime_h
      <<~'C'
        #ifndef HMX_RUNTIME_H
        #define HMX_RUNTIME_H
        #include "HAP_compute_res.h"
        #include "HAP_power.h"
        #include "qurt.h"

        typedef struct {
          unsigned int ctx;
          unsigned char* vtcm;
          unsigned int vtcm_bytes;
        } hmx_rt_t;

        static inline int hmx_rt_power(void* client_ctx, int turbo) {
          HAP_power_request_t r = {0};
          r.type = HAP_power_set_HVX;
          r.hvx.power_up = 1;
          int rc = HAP_power_set(client_ctx, &r);
          HAP_power_request_t d = {0};
          d.type = HAP_power_set_DCVS_v2;
          d.dcvs_v2.dcvs_enable = 0;
          d.dcvs_v2.set_dcvs_params = 1;
          d.dcvs_v2.dcvs_option = HAP_DCVS_V2_PERFORMANCE_MODE;
          if (turbo) {
            d.dcvs_v2.dcvs_params.target_corner = HAP_DCVS_VCORNER_TURBO;
            d.dcvs_v2.dcvs_params.min_corner = HAP_DCVS_VCORNER_TURBO;
            d.dcvs_v2.dcvs_params.max_corner = HAP_DCVS_VCORNER_TURBO;
          }
          rc |= HAP_power_set(client_ctx, &d);
          HAP_power_request_t x = {0};
          x.type = HAP_power_set_HMX;
          x.hmx.power_up = 1;
          return rc | HAP_power_set(client_ctx, &x);
        }

        static inline int hmx_rt_acquire(hmx_rt_t* rt, unsigned int bytes) {
          compute_res_attr_t attr;
          HAP_compute_res_attr_init(&attr);
          HAP_compute_res_attr_set_vtcm_param_v2(&attr, (bytes + 0xFFFF) & ~0xFFFFu, 0, 0);
          HAP_compute_res_attr_set_hmx_param(&attr, 1);
          rt->ctx = HAP_compute_res_acquire(&attr, 100000);
          if (!rt->ctx) return -1;
          void* p = 0;
          HAP_compute_res_attr_get_vtcm_ptr_v2(&attr, &p, &rt->vtcm_bytes);
          rt->vtcm = (unsigned char*)p;
          return p ? 0 : -1;
        }
        static inline int hmx_rt_lock(hmx_rt_t* rt) {
          int rc = qurt_hvx_lock(QURT_HVX_MODE_128B);
          return rc ? rc : HAP_compute_res_hmx_lock(rt->ctx);
        }
        static inline void hmx_rt_unlock(hmx_rt_t* rt) {
          HAP_compute_res_hmx_unlock(rt->ctx);
          qurt_hvx_unlock();
        }
        static inline void hmx_rt_release(hmx_rt_t* rt) { HAP_compute_res_release(rt->ctx); }
        #endif
      C
    end

    # Packs row-major int8 W[K, N] into HMX ":cm" 64-col x 32-K 2 KB blocks
    # (exact parity with hmx_pack_w_u8cm in hmx_gemm_u8.h).
    def self.pack_w_u8cm(w_flat, k, n)
      raise Error, "K must be a positive multiple of 32" unless k > 0 && (k % 32).zero?
      raise Error, "N must be a positive multiple of 64" unless n > 0 && (n % 64).zero?
      raise Error, "expected #{k * n} weights, got #{w_flat.size}" unless w_flat.size == k * n

      out = Array.new(k * n, 0)
      (n / 64).times do |jb|
        (k / 32).times do |kb|
          base = (jb * (k / 32) + kb) * 2048
          2.times do |h|
            32.times do |kk|
              32.times do |c|
                out[base + 1024 * h + 128 * (kk / 4) + 4 * c + (kk % 4)] =
                  w_flat[(kb * 32 + kk) * n + jb * 64 + 32 * h + c]
              end
            end
          end
        end
      end
      out
    end

    # VTCM buffer layout for HMX u8cm GEMM (exact parity with hmx_gemm_u8_layout).
    def self.gemm_u8_vtcm_layout(m, k, n, resident_w: false)
      raise Error, "M, K, N must be positive" unless m > 0 && k > 0 && n > 0
      raise Error, "K must be a multiple of 32 and N a multiple of 64" unless (k % 32).zero? && (n % 64).zero?

      mt = (m + 63) / 64
      kt = k / 32
      wgrp = kt * 8192
      off = 0
      a_off = off
      a_bytes = mt * kt * 2048
      off += a_bytes
      w0 = off
      off += resident_w ? k * n : wgrp
      w1 = off
      off += resident_w ? 0 : wgrp
      c_off = off
      off += 4 * 2048
      t_off = off
      off += 4 * 256
      {
        a_off: a_off,
        w_off: [w0, w1],
        c_off: c_off,
        t_off: t_off,
        total_bytes: off,
        a_span_fits_256kb: (kt * 2048) <= HMX_VTCM_WINDOW
      }
    end

    # Emits portable C helpers hmx_pack_w_u8cm and hmx_gemm_u8_layout for host/DSP builds.
    def self.emit_gemm_u8_helpers_c
      <<~'C'
        #include <stddef.h>
        #include <stdint.h>

        static inline void hmx_pack_w_u8cm(const int8_t* W, int K, int N, int8_t* out) {
          for (int jb = 0; jb < N / 64; jb++)
            for (int kb = 0; kb < K / 32; kb++) {
              int8_t* t = out + ((size_t)jb * (K / 32) + kb) * 2048;
              for (int h = 0; h < 2; h++)
                for (int k = 0; k < 32; k++)
                  for (int c = 0; c < 32; c++)
                    t[1024 * h + 128 * (k / 4) + 4 * c + k % 4] = W[(size_t)(kb * 32 + k) * N + jb * 64 + 32 * h + c];
            }
        }

        static inline size_t hmx_gemm_u8_layout(int M, int K, int N, int resident_w, size_t* a_off, size_t* w_off,
                                                size_t* c_off, size_t* t_off) {
          size_t mt = (M + 63) / 64, kt = K / 32, off = 0;
          size_t wgrp = kt * 8192;
          if (a_off) *a_off = off;
          off += mt * kt * 2048;
          if (w_off) w_off[0] = off;
          off += resident_w ? (size_t)K * N : wgrp;
          if (w_off) w_off[1] = off;
          off += resident_w ? 0 : wgrp;
          if (c_off) *c_off = off;
          off += 4 * 2048;
          if (t_off) *t_off = off;
          off += 4 * 256;
          return off;
        }
      C
    end
  end
end
