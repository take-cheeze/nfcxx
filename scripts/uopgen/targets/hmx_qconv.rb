# frozen_string_literal: true
# Hexagon V69 HMX QDQ 1x1 and kxk convolution parameter packer and flat-padded
# crouton geometry planner in Ruby.
#
# Ports qc_pack_params (QC_FAST & QC_EXACT) from hmx_qconv.h and qc_geom2,
# qc_flat_pack/unpack, qc_pack_wk from hmx_qconv3.h (onnxsim/tinygrad
# test/external/dsp/hand/hmx/).
module UopGen
  module HMXQConv
    class Error < StandardError; end

    PLANE_SCALES = [0x6000, 0x4000, 0x2000, 0x0800].freeze

    def self.f32_round(v)
      [v.to_f].pack("e").unpack1("e")
    end

    def self.f64_to_fp16(x)
      sgn = x < 0 ? 0x8000 : 0
      x = -x if x < 0
      return sgn | 0x7c00 if x >= 65_520.0

      e = 15
      m = x
      if m >= 2.0
        while m >= 2.0 && e < 30
          m /= 2.0
          e += 1
        end
      else
        while m < 1.0 && e > 1
          m *= 2.0
          e -= 1
        end
      end
      e = 0 if m < 1.0
      q = m * 1024.0
      r = q.to_i
      fr = q - r.to_f
      r += 1 if fr > 0.5 || (fr == 0.5 && (r & 1) == 1)
      return sgn | r if e.zero?

      if r == 2048
        r = 1024
        e += 1
        return sgn | 0x7c00 if e >= 31
      end
      sgn | ((e << 10) | (r - 1024))
    end

    def self.rne_i64(x)
      f = x.floor
      fr = x - f
      if fr > 0.5
        f + 1
      elsif fr < 0.5
        f
      else
        f.even? ? f : f + 1
      end
    end

    def self.bitlen(v)
      v = v.to_i
      return 0 if v <= 0

      v.bit_length
    end

    # Host-side QC_FAST + QC_EXACT parameter packing for an N-output layer (N % 32 == 0).
    # w_kmajor: int8 [K, N] flat array, bq: int32 [N], sw: float [N].
    def self.qc_pack_params(w_kmajor, k, n, bq, zx:, sx:, sw:, sy:, zy:, relu: false)
      raise Error, "N must be a positive multiple of 32" unless n > 0 && (n % 32).zero?
      raise Error, "w_kmajor size mismatch" unless w_kmajor.size == k * n
      raise Error, "bq/sw size mismatch" unless bq.size == n && sw.size == n

      hdr = { zy: zy, lo: relu ? zy : 0, relu: relu ? 1 : 0, n: n }
      blocks = (n / 32).times.map do |j|
        tbl_fast = Array.new(64, 0)
        tbl_plane = Array.new(4) { Array.new(64, 0) }
        l_arr = Array.new(32, 0)
        bm_arr = Array.new(32, 0)
        f_arr = Array.new(32, 0)
        half_arr = Array.new(32, 0)
        mask_arr = Array.new(32, 0)
        win_arr = Array.new(32, 0)
        mf_arr = Array.new(32, 0.0)

        32.times do |c|
          col = 32 * j + c
          sumw = 0
          suma = 0
          k.times do |kk|
            wv = w_kmajor[kk * n + col]
            sumw += wv
            suma += wv.abs
          end
          bex = bq[col] - zx * sumw
          m = f32_round(f32_round(sx.to_f * sw[col].to_f) / sy.to_f)
          mf_arr[c] = m

          sh = f64_to_fp16(f32_round(512.0 * m))
          exp_s = ((sh >> 10) & 31) - 15
          center = (4 - exp_s >= 0) ? (1 << (4 - exp_s)) : 0
          bf = bex + rne_i64(zy.to_f / m) + center
          tbl_fast[c] = (1 << 22) | sh
          tbl_fast[32 + c] = bf & 0xffff_ffff
          4.times do |p|
            tbl_plane[p][c] = PLANE_SCALES[p]
            tbl_plane[p][32 + c] = bex & 0xffff_ffff
          end

          bound = 255 * suma + bex.abs
          l_shift = [30 - bitlen(bound), 0].max
          e = Math.log2(m).floor
          f_bits = l_shift - e - 1
          if f_bits > 21
            f_bits = 21
            l_shift = [f_bits + e + 1, 0].max
          end
          f_bits = 1 if f_bits < 1
          bmd = Math.ldexp(m, f_bits + 31 - l_shift)
          bm = [rne_i64(bmd), 2_147_483_647].min

          err = 2.0 + Math.ldexp(1.0, 31) * (bmd - bm.to_f).abs / (bmd > 0 ? bmd : 1.0) + Math.ldexp(1.0, f_bits - 16)
          ab = bitlen(bound)
          err += Math.ldexp(m, f_bits + ab - 25) if ab > 24 && Math.ldexp(m, 24) < 1024.0

          if bound.to_f * m < 0.25
            l_arr[c] = 0
            bm_arr[c] = 0
            f_arr[c] = 1
            half_arr[c] = 1
            mask_arr[c] = 1
            win_arr[c] = 0
          else
            l_arr[c] = l_shift
            bm_arr[c] = bm
            f_arr[c] = f_bits
            half_arr[c] = 1 << (f_bits - 1)
            mask_arr[c] = (1 << f_bits) - 1
            win_arr[c] = err.ceil + 1
          end
        end

        {
          tbl_fast: tbl_fast,
          tbl_plane: tbl_plane,
          L: l_arr, bm: bm_arr, F: f_arr,
          half: half_arr, mask: mask_arr, win: win_arr,
          mf: mf_arr
        }
      end

      { hdr: hdr, blocks: blocks }
    end

    # Flat-padded crouton geometry for kxk convolution (hmx_qconv3.h qc_geom2).
    def self.qc_geom(h, w, pad_h: 1, pad_w: 1)
      raise Error, "H, W must be positive" unless h > 0 && w > 0

      wp = (w + pad_w + 3) & ~3
      m0 = (64 - (pad_h * wp) % 64) % 64
      m0 += 64 if m0 < pad_w + 1
      last = m0 + (h + 2 * pad_h) * wp + 64
      nblk = (last + 63) / 64 + 1
      {
        h: h, w: w, p: pad_h, q: pad_w, wp: wp, m0: m0, nblk: nblk,
        oblk: (m0 + pad_h * wp) / 64,
        nob: (h * wp + 63) / 64
      }
    end

    def self.qc_geom_pix(g, y, x)
      g[:m0] + (y + g[:p]) * g[:wp] + x
    end

    def self.qc_geom_bytes(g, kt)
      g[:nblk] * kt * 2048
    end

    # Packs NHWC uint8 [H, W, C] (C % 32 == 0) into flat padded crouton buffer filled with zx.
    def self.qc_flat_pack(x, h, w, c, zx, g)
      raise Error, "C must be a positive multiple of 32" unless c > 0 && (c % 32).zero?
      raise Error, "expected #{h * w * c} bytes, got #{x.size}" unless x.size == h * w * c

      kt = c / 32
      out = Array.new(qc_geom_bytes(g, kt), zx & 0xff)
      h.times do |yy|
        w.times do |xx|
          p_idx = qc_geom_pix(g, yy, xx)
          blk = p_idx / 64
          row = p_idx % 64
          src_base = (yy * w + xx) * c
          kt.times do |kb|
            dst_base = (blk * kt + kb) * 2048 + 32 * row
            out[dst_base, 32] = x[src_base + 32 * kb, 32]
          end
        end
      end
      out
    end

    # Unpacks flat padded crouton buffer back to NHWC [H * W * N].
    def self.qc_flat_unpack(buf, g, n)
      raise Error, "N must be a positive multiple of 32" unless n > 0 && (n % 32).zero?

      nt = n / 32
      out = Array.new(g[:h] * g[:w] * n, 0)
      g[:h].times do |yy|
        g[:w].times do |xx|
          p_idx = qc_geom_pix(g, yy, xx)
          blk = p_idx / 64
          row = p_idx % 64
          dst_base = (yy * g[:w] + xx) * n
          nt.times do |j|
            src_base = (blk * nt + j) * 2048 + 32 * row
            out[dst_base + 32 * j, 32] = buf[src_base, 32]
          end
        end
      end
      out
    end

    # Packs ONNX [N, C, k, k] weights into tap-major k-major [k*k*Cp, N] and HMX :deep blocks.
    def self.qc_pack_wk(w_onnx, n, c, k)
      raise Error, "N must be a positive multiple of 64" unless n > 0 && (n % 64).zero?
      raise Error, "k must be odd and in 1..7" unless k.odd? && k.between?(1, 7)

      kk = k * k
      raise Error, "weight size mismatch" unless w_onnx.size == n * c * kk

      cp = (c + 31) & ~31
      kt = cp / 32
      wk = Array.new(kk * cp * n, 0)
      kk.times do |t|
        c.times do |ch|
          n.times do |oc|
            wk[(t * cp + ch) * n + oc] = w_onnx[(oc * c + ch) * kk + t]
          end
        end
      end

      wp = Array.new((n / 64) * kk * kt * 2048, 0)
      (n / 64).times do |grp|
        kk.times do |t|
          kt.times do |kb|
            base = ((grp * kk + t) * kt + kb) * 2048
            2.times do |half|
              32.times do |kq|
                32.times do |cc|
                  wp[base + 1024 * half + 128 * (kq / 4) + 4 * cc + (kq % 4)] =
                    wk[(t * cp + 32 * kb + kq) * n + 64 * grp + 32 * half + cc]
                end
              end
            end
          end
        end
      end
      { wk: wk, wp: wp, cp: cp }
    end
  end
end
