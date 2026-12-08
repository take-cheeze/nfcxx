# frozen_string_literal: true
# Hexagon HVX vision & layout C-kernel emitters (NCHW->NHWC transpose, RoiAlign, ORT-exact NMS) in Ruby.
#
# Ports layout_kernels.h, roialign_kernel.h, and nms_kernel.h's ORT-exact scalar
# reference & HVX uncertainty-band constants from onnxsim/tinygrad
# (test/external/dsp/hand/{layout,roialign,rpn}/).
module UopGen
  module HexagonVision
    class Error < StandardError; end

    def self.emit_layout_transpose_h
      <<~'C'
        #ifndef FPN_LAYOUT_KERNELS_H
        #define FPN_LAYOUT_KERNELS_H

        static void transpose_chw_hwc_scalar(const float* in, float* out, int C, int HW, int p0, int p1) {
          for (int p = p0; p < p1; p += 32) {
            int pe = p + 32 < p1 ? p + 32 : p1;
            for (int c = 0; c < C; c++)
              for (int q = p; q < pe; q++) out[(long)q * C + c] = in[(long)c * HW + q];
          }
        }

        #if defined(__hexagon__) && defined(__HVX__)
        #include <hexagon_types.h>
        #include <hvx_hexagon_protos.h>

        static inline void fpn_l2fetch(const void* p, unsigned bytes) {
          unsigned long long ctl = ((unsigned long long)bytes << 32) | ((unsigned long long)bytes << 16) | 1ull;
          __asm__ __volatile__("l2fetch(%0,%1)" : : "r"(p), "r"(ctl));
        }

        static void transpose_chw_hwc_hvx(const float* in, float* out, int C, int HW, int p0, int p1, int pf) {
          for (int p = p0; p < p1; p += 32) {
            const int np = p1 - p < 32 ? p1 - p : 32;
            for (int c0 = 0; c0 < C; c0 += 32) {
              HVX_Vector v[32], t[32];
              if (pf && p + 32 < p1)
                for (int i = 0; i < 32; i++) fpn_l2fetch(in + (long)(c0 + i) * HW + p + 32, 128);
              for (int i = 0; i < 32; i++) v[i] = *(const HVX_UVector*)(in + (long)(c0 + i) * HW + p);
              for (int r = 0; r < 5; r++) {
                for (int i = 0; i < 16; i++) {
                  HVX_VectorPair w = Q6_W_vshuff_VVR(v[i + 16], v[i], -4);
                  t[2 * i] = Q6_V_lo_W(w);
                  t[2 * i + 1] = Q6_V_hi_W(w);
                }
                for (int i = 0; i < 32; i++) v[i] = t[i];
              }
              for (int j = 0; j < np; j++) *(HVX_Vector*)(out + (long)(p + j) * C + c0) = v[j];
            }
          }
        }
        #endif
        #endif
      C
    end

    def self.emit_roialign_h
      <<~'C'
        #ifndef ROIALIGN_KERNEL_H
        #define ROIALIGN_KERNEL_H

        typedef float roi_f32x32 __attribute__((vector_size(128)));
        #define ROI_MAX_NV 8

        static inline float roi_maxf(float a, float b) { return a > b ? a : b; }

        #ifdef __hexagon__
        static inline void roi_l2fetch(const void* p, unsigned bytes) {
          unsigned long long ctl = ((unsigned long long)bytes << 32) | ((unsigned long long)bytes << 16) | 1ull;
          __asm__ __volatile__("l2fetch(%0,%1)" : : "r"(p), "r"(ctl));
        }
        #else
        static inline __attribute__((unused)) void roi_l2fetch(const void* p, unsigned bytes) { (void)p; (void)bytes; }
        #endif

        static void roialign_hwc(const float* feat, int H, int W, int C, const float* rois, int R, int OH,
                                 int OW, int sr, float scale, float* out) {
          const int nv = C / 32;
          const float inv_count = 1.0f / (float)(sr * sr);
          for (int r = 0; r < R; r++) {
            const float x1 = rois[4 * r + 0] * scale, y1 = rois[4 * r + 1] * scale;
            const float x2 = rois[4 * r + 2] * scale, y2 = rois[4 * r + 3] * scale;
            const float bin_w = roi_maxf(x2 - x1, 1.0f) / (float)OW;
            const float bin_h = roi_maxf(y2 - y1, 1.0f) / (float)OH;
            for (int ph = 0; ph < OH; ph++) {
              for (int pw = 0; pw < OW; pw++) {
                roi_f32x32 acc[ROI_MAX_NV];
                for (int v = 0; v < nv; v++) acc[v] = (roi_f32x32){0};
                for (int iy = 0; iy < sr; iy++) {
                  float y = y1 + ph * bin_h + (iy + 0.5f) * bin_h / (float)sr;
                  for (int ix = 0; ix < sr; ix++) {
                    float x = x1 + pw * bin_w + (ix + 0.5f) * bin_w / (float)sr;
                    if (y < -1.0f || y > (float)H || x < -1.0f || x > (float)W) continue;
                    float yy = y <= 0.0f ? 0.0f : y, xx = x <= 0.0f ? 0.0f : x;
                    int y_lo = (int)yy, x_lo = (int)xx, y_hi, x_hi;
                    if (y_lo >= H - 1) { y_hi = y_lo = H - 1; yy = (float)y_lo; } else { y_hi = y_lo + 1; }
                    if (x_lo >= W - 1) { x_hi = x_lo = W - 1; xx = (float)x_lo; } else { x_hi = x_lo + 1; }
                    const float ly = yy - y_lo, lx = xx - x_lo, hy = 1.0f - ly, hx = 1.0f - lx;
                    const float w1 = hy * hx * inv_count, w2 = hy * lx * inv_count;
                    const float w3 = ly * hx * inv_count, w4 = ly * lx * inv_count;
                    const roi_f32x32* p1 = (const roi_f32x32*)(feat + ((long)y_lo * W + x_lo) * C);
                    const roi_f32x32* p2 = (const roi_f32x32*)(feat + ((long)y_lo * W + x_hi) * C);
                    const roi_f32x32* p3 = (const roi_f32x32*)(feat + ((long)y_hi * W + x_lo) * C);
                    const roi_f32x32* p4 = (const roi_f32x32*)(feat + ((long)y_hi * W + x_hi) * C);
                    for (int v = 0; v < nv; v++) acc[v] += p1[v] * w1 + p2[v] * w2 + p3[v] * w3 + p4[v] * w4;
                  }
                }
                roi_f32x32* o = (roi_f32x32*)(out + (((long)r * OH + ph) * OW + pw) * C);
                for (int v = 0; v < nv; v++) o[v] = acc[v];
              }
            }
          }
        }
        #endif
      C
    end

    def self.emit_nms_h
      <<~'C'
        #ifndef NMS_KERNEL_H
        #define NMS_KERNEL_H

        #define NMS_EPS (1.0f / 8388608.0f)
        #define NMS_K1M (8.0f * NMS_EPS)
        #define NMS_K2 (28.0f * NMS_EPS)
        #define NMS_SOA 7

        static inline void nms_maxmin(float lhs, float rhs, float* mn, float* mx) {
          if (lhs >= rhs) { *mn = rhs; *mx = lhs; } else { *mn = lhs; *mx = rhs; }
        }
        static inline float nms_fmax(float a, float b) { return a < b ? b : a; }
        static inline float nms_fmin(float a, float b) { return b < a ? b : a; }

        static int nms_suppress_exact(const float* box1, const float* box2, float iou_threshold) {
          float x1_min, x1_max, x2_min, x2_max, y1_min, y1_max, y2_min, y2_max;
          nms_maxmin(box1[1], box1[3], &x1_min, &x1_max);
          nms_maxmin(box2[1], box2[3], &x2_min, &x2_max);
          float ix_min = nms_fmax(x1_min, x2_min), ix_max = nms_fmin(x1_max, x2_max);
          if (ix_max <= ix_min) return 0;
          nms_maxmin(box1[0], box1[2], &y1_min, &y1_max);
          nms_maxmin(box2[0], box2[2], &y2_min, &y2_max);
          float iy_min = nms_fmax(y1_min, y2_min), iy_max = nms_fmin(y1_max, y2_max);
          if (iy_max <= iy_min) return 0;
          const float intersection_area = (ix_max - ix_min) * (iy_max - iy_min);
          if (intersection_area <= .0f) return 0;
          const float area1 = (x1_max - x1_min) * (y1_max - y1_min);
          const float area2 = (x2_max - x2_min) * (y2_max - y2_min);
          const float union_area = area1 + area2 - intersection_area;
          if (area1 <= .0f || area2 <= .0f || union_area <= .0f) return 0;
          return (intersection_area / union_area) > iou_threshold;
        }

        static void nms_order(const float* scores, int n, int* order, int* tmp) {
          for (int i = 0; i < n; i++) order[i] = i;
          for (int w = 1; w < n; w *= 2) {
            for (int lo = 0; lo < n; lo += 2 * w) {
              int mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
              int a = lo, b = mid, k = lo;
              while (a < mid && b < hi) tmp[k++] = scores[order[b]] > scores[order[a]] ? order[b++] : order[a++];
              while (a < mid) tmp[k++] = order[a++];
              while (b < hi) tmp[k++] = order[b++];
            }
            for (int i = 0; i < n; i++) order[i] = tmp[i];
          }
        }

        static int nms_scalar(const float* boxes, const float* scores, int n, float thr, int max_out,
                              int* sel, int* order, int* tmp) {
          nms_order(scores, n, order, tmp);
          int ns = 0;
          for (int k = 0; k < n && ns < max_out; k++) {
            const int c = order[k];
            int keep = 1;
            for (int j = 0; j < ns; j++)
              if (nms_suppress_exact(boxes + 4 * c, boxes + 4 * sel[j], thr)) { keep = 0; break; }
            if (keep) sel[ns++] = c;
          }
          return ns;
        }
        #endif
      C
    end

    # Ruby reference for NCHW -> NHWC transpose (C x HW -> HW x C).
    def self.transpose_chw_hwc_ref(input, c, hw)
      raise Error, "expected #{c * hw} elements" unless input.size == c * hw

      out = Array.new(c * hw)
      hw.times do |q|
        c.times { |ch| out[q * c + ch] = input[ch * hw + q] }
      end
      out
    end

    # Ruby reference for ORT-exact greedy NMS (boxes: [[y1,x1,y2,x2], ...]).
    def self.nms_ref(boxes, scores, iou_threshold:, max_out:)
      raise Error, "boxes/scores length mismatch" unless boxes.size == scores.size

      order = (0...boxes.size).sort_by { |i| [-scores[i].to_f, i] }
      kept = []
      order.each do |idx|
        break if kept.size >= max_out

        b1 = boxes[idx]
        suppressed = kept.any? do |k|
          b2 = boxes[k]
          x1_min, x1_max = b1[1] <= b1[3] ? [b1[1], b1[3]] : [b1[3], b1[1]]
          x2_min, x2_max = b2[1] <= b2[3] ? [b2[1], b2[3]] : [b2[3], b2[1]]
          ix_min = [x1_min, x2_min].max
          ix_max = [x1_max, x2_max].min
          next false if ix_max <= ix_min

          y1_min, y1_max = b1[0] <= b1[2] ? [b1[0], b1[2]] : [b1[2], b1[0]]
          y2_min, y2_max = b2[0] <= b2[2] ? [b2[0], b2[2]] : [b2[2], b2[0]]
          iy_min = [y1_min, y2_min].max
          iy_max = [y1_max, y2_max].min
          next false if iy_max <= iy_min

          inter = (ix_max - ix_min) * (iy_max - iy_min)
          next false if inter <= 0.0

          a1 = (x1_max - x1_min) * (y1_max - y1_min)
          a2 = (x2_max - x2_min) * (y2_max - y2_min)
          uni = a1 + a2 - inter
          next false if a1 <= 0.0 || a2 <= 0.0 || uni <= 0.0

          (inter / uni) > iou_threshold
        end
        kept << idx unless suppressed
      end
      kept
    end
  end
end
