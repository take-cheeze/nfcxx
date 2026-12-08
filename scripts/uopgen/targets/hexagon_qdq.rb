# frozen_string_literal: true
# Hexagon HMX QDQ grid lowering & DSP multi-kernel graph bundler in Ruby.
#
# Ports the core lowering and graph-packaging logic from onnxsim/tinygrad
# (tinygrad/nn/onnx_qdq.py and tinygrad/runtime/support/dsp_graph.py) onto UopGen:
#   - 32-channel-block (C/32, L, 32) padded grid sizing (r64, need_rows, grid_layout)
#   - ORT-exact fp32 QLinearAdd constants (add_consts) and Conv requant M (conv_requant_m)
#   - QDQ graph validation (Conv kxk s=1/2 pad=k//2 group=1, Add, MaxPool 3x3 s2 p1)
#   - dsp_graph.py C header bundler (emit_graph_h: G_NBUF, G_BYTES, G_OFF, g_run)
require_relative "../graph"

module UopGen
  module HexagonQDQ
    class Error < StandardError; end

    QT = Struct.new(:name, :c, :h, :w, :scale, :zp, keyword_init: true)

    def self.f32(x) = [x.to_f].pack("e").unpack1("e")
    def self.r64(n) = (n + 63) / 64 * 64
    def self.r128(n) = (n + 127) / 128 * 128

    # Rows a k x k / s window over a padded grid reads (output grid Ho x Wp padded to 64).
    def self.need_rows(h, w, pad, k, s, wp = nil)
      wp ||= w + 2 * pad
      ho = (h - 1) / s + 1
      (pad - k / 2) * (wp + 1) + s * (r64(ho * wp) - 1) + (k - 1) * wp + k
    end

    # ORT's QLinearAdd (MLAS) constants in fp32: ra = sa/sy, rb = sb/sy, fixed = zy - (ra*za + rb*zb).
    def self.add_consts(ta, tb, ty)
      ra = f32(f32(ta.scale) / f32(ty.scale))
      rb = f32(f32(tb.scale) / f32(ty.scale))
      fixed = f32(f32(ty.zp) - f32(f32(ra * f32(ta.zp)) + f32(rb * f32(tb.zp))))
      [ra, rb, fixed]
    end

    # ORT's Conv requantization multiplier: M = fp32(fp32(sx * sw) / sy).
    def self.conv_requant_m(sx, sw, sy)
      f32(f32(f32(sx) * f32(sw)) / f32(sy))
    end

    # Validates a sequence of QDQ ops and plans their 32-channel-blocked (Cb, L, 32) grids.
    # Each op is a Hash:
    #   { op: :conv, x: QT, y: QT, k:, s:, pad:, group: }
    #   { op: :add,  a: QT, b: QT, y: QT }
    #   { op: :maxpool, x: QT, y: QT, k: [3,3], s: [2,2], pads: [1,1,1,1] }
    def self.plan_qdq_grid(ops)
      raise Error, "plan_qdq_grid: empty ops" if ops.empty?
      grids = []
      ops.each_with_index do |op, idx|
        case op[:op]
        when :conv
          k = op.fetch(:k)
          s = op.fetch(:s)
          pad = op.fetch(:pad, k / 2)
          grp = op.fetch(:group, 1)
          unless [1, 2].include?(s) && pad == k / 2 && grp == 1 && k >= 1 && k.odd?
            raise Error, "Conv #{idx}: unsupported k=#{k} s=#{s} pad=#{pad} group=#{grp}"
          end
          x = op.fetch(:x)
          y = op.fetch(:y)
          cb_in = (x.c + 31) / 32
          cb_out = (y.c + 31) / 32
          rows = need_rows(x.h, x.w, pad, k, s)
          grids << { op: :conv, cb_in: cb_in, cb_out: cb_out, rows_in: rows,
                     in_bytes: cb_in * rows * 32, out_bytes: cb_out * r64(y.h * (y.w + 2)) * 32 }
        when :add
          a = op.fetch(:a)
          b = op.fetch(:b)
          y = op.fetch(:y)
          raise Error, "Add #{idx}: shape mismatch" unless [a.c, a.h, a.w] == [b.c, b.h, b.w]
          ra, rb, fixed = add_consts(a, b, y)
          cb = (y.c + 31) / 32
          grids << { op: :add, cb: cb, ra: ra, rb: rb, fixed: fixed, bytes: cb * y.h * y.w * 32 }
        when :maxpool
          k = op.fetch(:k, [3, 3])
          s = op.fetch(:s, [2, 2])
          pads = op.fetch(:pads, [1, 1, 1, 1])
          raise Error, "MaxPool #{idx}: unsupported #{k} #{s} #{pads}" unless k == [3, 3] && s == [2, 2] && pads[0] == 1
          x = op.fetch(:x)
          y = op.fetch(:y)
          raise Error, "MaxPool #{idx}: requantizing MaxPool unsupported" unless x.scale == y.scale && x.zp == y.zp
          cb = (x.c + 31) / 32
          rows = need_rows(x.h, x.w, 1, 3, 2)
          grids << { op: :maxpool, cb: cb, rows_in: rows, bytes: cb * rows * 32 }
        else
          raise Error, "unsupported QDQ op #{op[:op]}"
        end
      end
      grids
    end

    # Emits graph.h (matching tinygrad/runtime/support/dsp_graph.py: emit).
    # `calls`: [{ name:, kernel:, buf_ids: [...] }]
    # `buf_sizes`: Hash { buf_id => nbytes }
    # `const_offsets`: Hash { buf_id => blob_offset } (absent for non-constant buffers)
    def self.emit_graph_h(calls:, buf_sizes:, const_offsets:, input_id:, output_id:, blob_bytes:, vtcm_kb: 256)
      order = []
      seen = {}
      calls.each do |c|
        c[:buf_ids].each do |b|
          next if seen[b]
          seen[b] = true
          order << b
        end
      end
      idx = {}
      order.each_with_index { |b, i| idx[b] = i }
      kernels = calls.map { |c| c[:kernel] }.uniq

      rnd = ->(n) { r128(n) + 128 } # + 128 slack for HMX A packer unaligned row loads
      g_bytes = order.map { |b| rnd[buf_sizes.fetch(b)] }
      g_off = order.map { |b| const_offsets.fetch(b, -1) }
      lines = calls.each_with_index.map do |c, i|
        args = c[:buf_ids].map { |b| "B[#{idx.fetch(b)}]" }.join(", ")
        "  #{c[:kernel]}(#{args}); G_PROF(#{i + 1});  /* #{c[:name]} */"
      end

      [
        "/* generated by UopGen::HexagonQDQ: #{calls.size} kernel calls, #{kernels.size} distinct kernels, #{order.size} buffers */",
        "#define G_NBUF #{order.size}",
        "#define G_INPUT #{idx.fetch(input_id)}",
        "#define G_OUTPUT #{idx.fetch(output_id)}",
        "#define G_BLOB_BYTES #{blob_bytes}",
        "#define G_VTCM_KB #{vtcm_kb}",
        "static const unsigned G_BYTES[G_NBUF] = {#{g_bytes.join(", ")}};",
        "static const int G_OFF[G_NBUF] = {#{g_off.join(", ")}};",
        *kernels.map { |k| "void #{k}();" },
        "#ifndef G_PROF\n#define G_PROF(i)\n#endif  /* per-call timing hook: G_PROF(call index) after each call */",
        "static void g_run(unsigned char** B) {",
        *lines,
        "}"
      ].join("\n") + "\n"
    end

    # Emits dsp_graph.py's SIM_MAIN C harness for hexagon-sim (VTCM base, SSR bit 26, pcycle profiling).
    def self.emit_sim_main(input_bytes:, output_bytes:)
      <<~C
        #include <stdio.h>
        #include <stdlib.h>
        #include <string.h>
        extern unsigned long long hexagon_sim_read_pcycles(void);
        static unsigned long long g_prof[512], g_last;
        #define G_PROF(i) (g_prof[i] += hexagon_sim_read_pcycles() - g_last, g_last = hexagon_sim_read_pcycles())
        #define INPUT_BYTES #{input_bytes}
        #define OUTPUT_BYTES #{output_bytes}
        #include "graph.h"
        unsigned char* __hmx_vtcm;
        unsigned int __hmx_gen = 1;
        static void rd(const char* p, void* d, unsigned n) { FILE* f = fopen(p, "rb"); if (!f || fread(d, 1, n, f) != n) { printf("read %s\\n", p); exit(1); } fclose(f); }
        int main(int argc, char** argv) {
          int reps = argc > 1 ? atoi(argv[1]) : 1;
          unsigned base; __asm__ volatile("%0 = cfgbase" : "=r"(base));
          __hmx_vtcm = (unsigned char*)(*(volatile unsigned*)((base << 16) + 0x38) << 16);
          unsigned r; __asm__ volatile("%0 = ssr" : "=r"(r)); r |= 1u << 26; __asm__ volatile("ssr = %0; isync" :: "r"(r));
          unsigned char* blob = aligned_alloc(128, G_BLOB_BYTES + 128);
          rd("blob.bin", blob, G_BLOB_BYTES);
          unsigned char* B[G_NBUF];
          for (int i = 0; i < G_NBUF; i++) {
            B[i] = aligned_alloc(128, G_BYTES[i]);
            if (G_OFF[i] >= 0) memcpy(B[i], blob + G_OFF[i], G_BYTES[i]); else memset(B[i], 0, G_BYTES[i]);
          }
          rd("input.bin", B[G_INPUT], INPUT_BYTES);
          unsigned long long t0 = hexagon_sim_read_pcycles();
          for (int i = 0; i < reps; i++) { g_last = hexagon_sim_read_pcycles(); g_run(B); }
          unsigned long long t1 = hexagon_sim_read_pcycles();
          FILE* f = fopen("out.bin", "wb"); fwrite(B[G_OUTPUT], 1, OUTPUT_BYTES, f); fclose(f);
          printf("graph pcycles %llu\\n", (t1 - t0) / reps);
          for (int i = 0; i < 512 && g_prof[i]; i++) printf("call %d pcycles %llu\\n", i, g_prof[i] / reps);
          return 0;
        }
      C
    end

    # Hexagon v68+ qfloat (qf32) HVX intrinsics prelude and 2**x Horner polynomial (qf_ops.py / qfsim.py).
    QFLOAT_EXP2_POLY = [0.0013333558, 0.0096181291, 0.0555041087, 0.2402265070, 0.6931471806, 1.0].freeze

    QFLOAT_PRELUDE = <<~'C'
      typedef int32_t nfc_vi32 __attribute__((vector_size(128)));
      #if defined(__HVX__) && __HVX_ARCH__ >= 68
      static inline nfc_vi32 nfc_qf32_add(nfc_vi32 a, nfc_vi32 b) { return __builtin_HEXAGON_V6_vadd_qf32_128B(a, b); }
      static inline nfc_vi32 nfc_qf32_sub(nfc_vi32 a, nfc_vi32 b) { return __builtin_HEXAGON_V6_vsub_qf32_128B(a, b); }
      static inline nfc_vi32 nfc_qf32_mul(nfc_vi32 a, nfc_vi32 b) { return __builtin_HEXAGON_V6_vmpy_qf32_sf_128B(a, b); }
      static inline nfc_vi32 nfc_qf32_to_f32(nfc_vi32 a) { return __builtin_HEXAGON_V6_vconv_sf_qf32_128B(a); }
      static inline nfc_vi32 nfc_f32_to_qf32(nfc_vi32 a) { return __builtin_HEXAGON_V6_vconv_qf32_sf_128B(a); }
      #endif
    C

    # ORT-exact fp32 QLinearConv/QLinearMatMul requantization reference (hmxsim_rq.py: reference).
    def self.qdq_requant_ref(acc, bias, m, zy, lo)
      sum = acc + bias
      v = f32(f32(sum) * f32(m))
      lo_d = f32(lo - zy)
      hi_d = f32(255 - zy)
      clamped = v < lo_d ? lo_d : (v > hi_d ? hi_d : v)
      r = clamped.round(half: :even) + zy
      r < 0 ? 0 : (r > 255 ? 255 : r.to_i)
    end

    def self.emit_qdq_requant_c(zy:, lo:)
      <<~C
        static inline void nfc_qdq_requant(const int32_t* acc, const int32_t* bias, const float* m, uint8_t* y, int32_t n) {
          for (int32_t i = 0; i < n; i++) {
            float v = (float)(acc[i] + (bias ? bias[i] : 0)) * m[i];
            float lo_d = (float)(#{lo - zy});
            float hi_d = (float)(#{255 - zy});
            if (v < lo_d) v = lo_d;
            if (v > hi_d) v = hi_d;
            int32_t r = (int32_t)__builtin_nearbyintf(v) + #{zy};
            y[i] = (uint8_t)(r < 0 ? 0 : (r > 255 ? 255 : r));
          }
        }
      C
    end

    # ORT's QLinearAdd (MLAS) scalar reference & C kernel (onnx_qdq.py: add_ref / ops_dsp.hmx_qlinear_add).
    def self.qlinear_add_ref(a, b, ra, rb, fixed)
      v = f32(f32(rb * f32(b)) + f32(f32(ra * f32(a)) + f32(fixed)))
      r = v.round(half: :even).to_i
      r < 0 ? 0 : (r > 255 ? 255 : r)
    end

    def self.emit_qlinear_add_c(ra:, rb:, fixed:)
      ra_h = format("%a", f32(ra))
      rb_h = format("%a", f32(rb))
      fx_h = format("%a", f32(fixed))
      <<~C
        static inline void nfc_qlinear_add(const uint8_t* a, const uint8_t* b, uint8_t* y, int32_t n) {
          const float ra = (float)#{ra_h};
          const float rb = (float)#{rb_h};
          const float fixed = (float)#{fx_h};
          for (int32_t i = 0; i < n; i++) {
            float v = (rb * (float)b[i]) + ((ra * (float)a[i]) + fixed);
            int32_t r = (int32_t)__builtin_nearbyintf(v);
            y[i] = (uint8_t)(r < 0 ? 0 : (r > 255 ? 255 : r));
          }
        }
      C
    end

    # 32-channel-block ring-padding helper (onnx_qdq.py: canon / into_grid).
    def self.emit_qdq_ring_pad_c
      <<~C
        static inline void nfc_qdq_ring_pad(const uint8_t* src, uint8_t* dst, int32_t cb, int32_t h, int32_t w, int32_t wp, int32_t l_rows, uint8_t zp) {
          for (int32_t b = 0; b < cb; b++) {
            uint8_t* out = dst + (size_t)b * (size_t)l_rows * 32u;
            for (int32_t i = 0; i < l_rows * 32; i++) out[i] = zp;
            const uint8_t* in = src + (size_t)b * (size_t)h * (size_t)w * 32u;
            for (int32_t r = 0; r < h; r++) {
              for (int32_t c = 0; c < w * 32; c++) {
                out[((r + 1) * wp + 1) * 32 + c] = in[r * w * 32 + c];
              }
            }
          }
        }
      C
    end
  end
end
