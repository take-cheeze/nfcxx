# frozen_string_literal: true
# Hexagon HVX Multi-Scale Deformable Attention (MSDA) shape/buffer planner &
# MCC V69 qf16/qf32 elementwise HVX helpers in Ruby.
#
# Ports msda_shape.h / msda_kernel.h's contract and mcc/mb_hvx.h's HVX
# primitives from onnxsim/tinygrad (test/external/dsp/hand/{msda,mcc}/).
module UopGen
  module HexagonAttention
    class Error < StandardError; end

    MSDA_MAX_L = 8
    MSDA_MAX_NV = 8
    MSDA_MAX_D = 256
    MSDA_SHAPE_HDR = 15

    MSDA_LOC = 0
    MSDA_REF_PIX = 1
    MSDA_REF_BOX = 2
    MSDA_F32 = 0
    MSDA_U8 = 1

    # Validates an MSDA shape descriptor (exact parity with msda_check).
    def self.msda_check(a)
      nv = a[:nv]; l = a[:l]; s = a[:s]; m = a[:m]; d = a[:d]; p_pts = a[:p]; q = a[:q]
      no = a[:no]; mode = a[:mode]; vdtype = a[:vdtype] || MSDA_F32
      if nv < 1 || nv > MSDA_MAX_NV || l < 1 || l > MSDA_MAX_L || m < 1 || d < 1 || d > MSDA_MAX_D ||
         p_pts < 1 || q < 1 || ![1, nv].include?(no) || !mode.between?(MSDA_LOC, MSDA_REF_BOX) ||
         ![MSDA_F32, MSDA_U8].include?(vdtype)
        raise Error, "invalid MSDA top-level shape"
      end
      if mode != MSDA_LOC
        nvr = a[:nvr]; rl = a[:rl]; r = a[:r]; rd = a[:rd]
        if ![1, nv].include?(nvr) || ![1, l].include?(rl) || r < 1 || ![2, 4].include?(rd) ||
           (mode == MSDA_REF_BOX && rd != 4)
          raise Error, "invalid MSDA reference shape"
        end
      end
      l.times do |lv|
        h = a[:h][lv]; w = a[:w][lv]; st = a[:start][lv]
        raise Error, "invalid MSDA level #{lv}" if h < 1 || w < 1 || st < 0 || st + h * w > s
      end
      true
    end

    # Packs MSDA descriptor into int32 array (msda_shape_pack).
    def self.msda_shape_pack(a)
      msda_check(a)
      out = [
        a[:nv], a[:l], a[:s], a[:m], a[:d], a[:p], a[:q], a[:no], a[:mode],
        a[:nvr] || 0, a[:rl] || 0, a[:r] || 0, a[:rd] || 0,
        a[:has_vis] ? 1 : 0, a[:vdtype] || MSDA_F32
      ]
      a[:l].times { |lv| out.push(a[:h][lv], a[:w][lv], a[:start][lv]) }
      out
    end

    # Unpacks int32 array into MSDA descriptor (msda_shape_unpack).
    def self.msda_shape_unpack(arr)
      raise Error, "malformed MSDA shape array" if arr.size < MSDA_SHAPE_HDR
      l = arr[1]
      raise Error, "invalid MSDA levels #{l}" if l < 1 || l > MSDA_MAX_L || arr.size < MSDA_SHAPE_HDR + 3 * l

      h = []
      w = []
      st = []
      l.times do |lv|
        h << arr[MSDA_SHAPE_HDR + 3 * lv]
        w << arr[MSDA_SHAPE_HDR + 3 * lv + 1]
        st << arr[MSDA_SHAPE_HDR + 3 * lv + 2]
      end
      a = {
        nv: arr[0], l: l, s: arr[2], m: arr[3], d: arr[4], p: arr[5], q: arr[6], no: arr[7],
        mode: arr[8], nvr: arr[9], rl: arr[10], r: arr[11], rd: arr[12],
        has_vis: arr[13] != 0, vdtype: arr[14], h: h, w: w, start: st
      }
      msda_check(a)
      a
    end

    # Buffer element counts (msda_n_value/loc/ref/attw/vis/out).
    def self.msda_buffer_counts(a)
      msda_check(a)
      {
        value: a[:nv] * a[:s] * a[:m] * a[:d],
        loc: a[:q] * a[:m] * a[:no] * a[:l] * a[:p] * 2,
        ref: a[:mode] == MSDA_LOC ? 0 : a[:nvr] * a[:q] * a[:rl] * a[:r] * a[:rd],
        attw: a[:q] * a[:m] * a[:no] * a[:l] * a[:p],
        vis: a[:nv] * a[:q],
        out: a[:q] * a[:m] * a[:d]
      }
    end

    def self.emit_msda_shape_h
      <<~'C'
        #ifndef MSDA_SHAPE_H
        #define MSDA_SHAPE_H
        #include <stdint.h>

        #define MSDA_MAX_L 8
        #define MSDA_MAX_NV 8
        #define MSDA_MAX_D 256
        #define MSDA_SHAPE_HDR 15
        #define MSDA_SHAPE_LEN(L) (MSDA_SHAPE_HDR + 3 * (L))
        enum { MSDA_LOC = 0, MSDA_REF_PIX = 1, MSDA_REF_BOX = 2 };
        enum { MSDA_F32 = 0, MSDA_U8 = 1 };

        typedef struct {
          int NV, L, H[MSDA_MAX_L], W[MSDA_MAX_L], start[MSDA_MAX_L], S, M, D, P, Q, NO, mode;
          int NVR, RL, R, RD, vdtype, has_vis;
        } msda_args_t;

        static inline int msda_check(const msda_args_t* A) {
          if (A->NV < 1 || A->NV > MSDA_MAX_NV || A->L < 1 || A->L > MSDA_MAX_L || A->M < 1 || A->D < 1 || A->D > MSDA_MAX_D ||
              A->P < 1 || A->Q < 1 || (A->NO != 1 && A->NO != A->NV) || A->mode < MSDA_LOC || A->mode > MSDA_REF_BOX ||
              (A->vdtype != MSDA_F32 && A->vdtype != MSDA_U8))
            return -1;
          if (A->mode != MSDA_LOC &&
              ((A->NVR != 1 && A->NVR != A->NV) || (A->RL != 1 && A->RL != A->L) || A->R < 1 || (A->RD != 2 && A->RD != 4) ||
               (A->mode == MSDA_REF_BOX && A->RD != 4)))
            return -1;
          for (int l = 0; l < A->L; l++)
            if (A->H[l] < 1 || A->W[l] < 1 || A->start[l] < 0 || (long)A->start[l] + (long)A->H[l] * A->W[l] > A->S) return -1;
          return 0;
        }

        static inline int msda_shape_pack(const msda_args_t* a, int32_t* s) {
          const int32_t h[MSDA_SHAPE_HDR] = {a->NV, a->L, a->S, a->M, a->D, a->P, a->Q, a->NO, a->mode, a->NVR, a->RL, a->R, a->RD,
                                             a->has_vis != 0, a->vdtype};
          for (int i = 0; i < MSDA_SHAPE_HDR; i++) s[i] = h[i];
          for (int l = 0; l < a->L; l++) {
            s[MSDA_SHAPE_HDR + 3 * l] = a->H[l];
            s[MSDA_SHAPE_HDR + 3 * l + 1] = a->W[l];
            s[MSDA_SHAPE_HDR + 3 * l + 2] = a->start[l];
          }
          return MSDA_SHAPE_LEN(a->L);
        }

        static inline int msda_shape_unpack(const int32_t* s, int n, msda_args_t* a) {
          if (n < MSDA_SHAPE_HDR || s[1] < 1 || s[1] > MSDA_MAX_L || n < MSDA_SHAPE_LEN(s[1])) return -1;
          a->NV = s[0]; a->L = s[1]; a->S = s[2]; a->M = s[3]; a->D = s[4]; a->P = s[5]; a->Q = s[6]; a->NO = s[7];
          a->mode = s[8]; a->NVR = s[9]; a->RL = s[10]; a->R = s[11]; a->RD = s[12]; a->has_vis = s[13] != 0; a->vdtype = s[14];
          for (int l = 0; l < a->L; l++) {
            a->H[l] = s[MSDA_SHAPE_HDR + 3 * l];
            a->W[l] = s[MSDA_SHAPE_HDR + 3 * l + 1];
            a->start[l] = s[MSDA_SHAPE_HDR + 3 * l + 2];
          }
          return a->has_vis;
        }
        #endif
      C
    end

    def self.emit_mb_hvx_primitives_h
      <<~'C'
        #ifndef MB_HVX_PRIMITIVES_H
        #define MB_HVX_PRIMITIVES_H
        #if defined(__hexagon__) && defined(__HVX__)
        #include <hexagon_types.h>
        #include <hvx_hexagon_protos.h>
        typedef HVX_Vector mbV;
        typedef HVX_VectorPair mbW;
        #define MBV_HMUL(a, b) Q6_Vhf_equals_Vqf16(Q6_Vqf16_vmpy_VhfVhf((a), (b)))
        #define MBV_HADD(a, b) Q6_Vhf_equals_Vqf16(Q6_Vqf16_vadd_VhfVhf((a), (b)))
        #define MBV_HSUB(a, b) Q6_Vhf_equals_Vqf16(Q6_Vqf16_vsub_VhfVhf((a), (b)))
        #define MBV_SF(q) Q6_Vsf_equals_Vqf32(q)
        static inline mbW mbv_widen(mbV x) { return Q6_Wqf32_vmpy_VhfVhf(x, Q6_Vh_vsplat_R(0x3C00)); }
        static inline mbV mbv_narrow(mbV hi, mbV lo) { return Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(hi, lo)); }
        static inline mbV mbv_lanesum(mbV a) {
          for (int s = 64; s >= 4; s >>= 1) a = Q6_Vqf32_vadd_Vqf32Vqf32(a, Q6_V_vror_VR(a, s));
          return a;
        }
        static inline mbV mbv_rowmax(mbV a) {
          for (int s = 64; s >= 4; s >>= 1) a = Q6_Vhf_vmax_VhfVhf(a, Q6_V_vror_VR(a, s));
          return a;
        }
        static inline mbV mbv_srecip(mbV x) {
          union { float f; int i; } two_u = {2.0f};
          mbV y = Q6_Vw_vsub_VwVw(Q6_V_vsplat_R(0x7EF311C7), x), two = Q6_V_vsplat_R(two_u.i);
          for (int k = 0; k < 3; k++)
            y = MBV_SF(Q6_Vqf32_vmpy_VsfVsf(y, MBV_SF(Q6_Vqf32_vsub_VsfVsf(two, MBV_SF(Q6_Vqf32_vmpy_VsfVsf(x, y))))));
          return y;
        }
        #endif
        #endif
      C
    end
  end
end
