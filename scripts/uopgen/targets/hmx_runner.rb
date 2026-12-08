# frozen_string_literal: true
# Hexagon V69 HMX static graph runner planner (sources/taps, geometry unification,
# and 2048-byte aligned VTCM liveness allocator) in Ruby.
#
# Ports rn_model.h and rn_load.h's host-side planner from onnxsim/tinygrad
# (test/external/dsp/hand/hmx/runner/).
module UopGen
  module HMXRunner
    class Error < StandardError; end

    RN_CONV = 1
    RN_ADD = 2
    RN_MAXPOOL = 3
    RN_SRC_PHASE = 0
    RN_SRC_SHIFT = 1

    def self.floordiv2(v)
      v >= 0 ? v / 2 : -((-v + 1) / 2)
    end

    # Builds phase / column-shift sources and tap tables for a stride-s kxk op (rn_sources).
    def self.plan_sources(k, s)
      raise Error, "k must be odd and in 1..7" unless k.odd? && k.between?(1, 7)
      raise Error, "stride must be 1 or 2" unless [1, 2].include?(s)

      p_half = k / 2
      sources = []
      idx = Array.new(4) { Array.new(8, -2) }
      idx[0][3] = -1 if s == 1
      tap_src = Array.new(k * k, 0)
      tap_drow = Array.new(k * k, 0)

      (k * k).times do |t|
        dy = t / k - p_half
        dx = t % k - p_half
        if s == 1
          ph = 0
          c = dx
          drow = dy
        else
          py = dy & 1
          px = dx & 1
          ph = 2 * py + px
          drow = floordiv2(dy)
          c = floordiv2(dx)
          2.times do |q|
            pq = 2 * py + q
            if idx[pq][3] == -2
              idx[pq][3] = sources.size
              sources << { kind: RN_SRC_PHASE, a: pq, c: 0 }
            end
          end
        end
        if idx[ph][c + 3] == -2
          idx[ph][c + 3] = sources.size
          sources << { kind: RN_SRC_SHIFT, a: idx[ph][3], c: c }
        end
        tap_src[t] = idx[ph][c + 3]
        tap_drow[t] = drow
      end

      { sources: sources, tap_src: tap_src, tap_drow: tap_drow }
    end

    # First-fit 2048-byte aligned VTCM interval allocator (rn_alloc in rn_load.h).
    class VTCMAllocator
      attr_reader :peak, :live

      def initialize
        @live = []
        @peak = 0
      end

      def alloc(len, last_op, now_op)
        aligned = (len + 2047) & ~2047
        @live.reject! { |b| b[:end] < now_op }
        @live.sort_by! { |b| b[:off] }
        off = 0
        @live.each do |b|
          break if b[:off] >= off + aligned
          off = b[:off] + b[:len] if b[:off] + b[:len] > off
        end
        @live << { off: off, len: aligned, end: last_op }
        @peak = off + aligned if off + aligned > @peak
        off
      end
    end

    def self.qc_geom2(h, w, pad_h, pad_w)
      wp = (w + pad_w + 3) & ~3
      m0 = (64 - (pad_h * wp) % 64) % 64
      m0 += 64 if m0 < pad_w + 1
      last = m0 + (h + 2 * pad_h) * wp + 64
      nblk = (last + 63) / 64 + 1
      { h: h, w: w, p: pad_h, q: pad_w, wp: wp, m0: m0, nblk: nblk }
    end

    # Union-find geometry unification + liveness-based VTCM planning for a static op list.
    # tensors: [{ c:, h:, w:, zp:, scale: }, ...]
    # ops: [{ type: :conv|:add|:maxpool, x:, x2: nil, y:, k: 1, s: 1 }, ...]
    def self.plan_graph(tensors:, ops:, input:, output:)
      nt = tensors.size
      par = (0...nt).to_a
      find = lambda do |i|
        par[i] = find.call(par[i]) if par[i] != i
        par[i]
      end
      pad_req = Array.new(nt, 1)

      ops.each do |o|
        if o[:type] == :add
          par[find.call(o[:x2])] = find.call(o[:x])
          par[find.call(o[:y])] = find.call(o[:x])
        elsif o[:type] == :conv && (o[:s] || 1) == 1
          par[find.call(o[:y])] = find.call(o[:x])
        end
      end

      ops.each do |o|
        need =
          if o[:type] == :add
            1
          elsif (o[:s] || 1) == 1
            (o[:k] || 1) / 2
          else
            (((o[:k] || 1) / 2) + 1) / 2
          end
        r = find.call(o[:y])
        pad_req[r] = need if need > pad_req[r]
      end

      # Input stays in DDR when only stride-2 ops read it.
      in_ddr = ops.all? do |o|
        uses_in = (o[:x] == input) || (o[:type] == :add && o[:x2] == input)
        !uses_in || (o[:type] != :add && (o[:s] || 1) == 2)
      end

      last_use = Array.new(nt, -1)
      last_use[output] = ops.size
      ops.each_with_index do |o, idx|
        last_use[o[:x]] = idx if idx > last_use[o[:x]]
        last_use[o[:x2]] = idx if o[:type] == :add && idx > last_use[o[:x2]]
        last_use[o[:y]] = idx if idx > last_use[o[:y]]
      end

      alloc = VTCMAllocator.new
      t_plans = tensors.each_with_index.map do |t, id|
        r = find.call(id)
        cp = (t[:c] + 31) & ~31
        g = qc_geom2(t[:h], t[:w], pad_req[r], pad_req[r])
        bytes = g[:nblk] * (cp / 32) * 2048
        { id: id, c: t[:c], cp: cp, g: g, bytes: bytes, in_ddr: (id == input && in_ddr), off: nil }
      end

      # Allocate input if it must live in VTCM.
      t_plans[input][:off] = alloc.alloc(t_plans[input][:bytes], last_use[input], 0) unless t_plans[input][:in_ddr]

      op_plans = ops.each_with_index.map do |o, idx|
        y_plan = t_plans[o[:y]]
        y_plan[:off] = alloc.alloc(y_plan[:bytes], last_use[o[:y]], idx)
        src_info = o[:type] == :add ? { sources: [], tap_src: [], tap_drow: [] } : plan_sources(o[:k] || 1, o[:s] || 1)
        src_offs = src_info[:sources].map { alloc.alloc(y_plan[:bytes], idx, idx) }
        {
          op_index: idx,
          type: o[:type],
          x: o[:x], x2: o[:x2], y: o[:y],
          sources: src_info[:sources].each_with_index.map { |s, si| s.merge(off: src_offs[si]) },
          tap_src: src_info[:tap_src],
          tap_drow: src_info[:tap_drow]
        }
      end

      { tensors: t_plans, ops: op_plans, vtcm_bytes: alloc.peak, input_in_ddr: in_ddr }
    end

    def self.emit_rn_model_h
      <<~'C'
        #ifndef RN_MODEL_H
        #define RN_MODEL_H
        #include <stdint.h>

        #define RN_MAX_T 64
        #define RN_MAX_OPS 64
        #define RN_MAX_SRC 16
        #define QC_MAX_TAPS 49

        enum { RN_CONV = 1, RN_ADD = 2, RN_MAXPOOL = 3 };
        enum { RN_SRC_PHASE = 0, RN_SRC_SHIFT = 1 };

        typedef struct {
          int H, W, Wp, M0, nblk, P, Q;
        } rn_geom_t;

        typedef struct {
          int c, cp, h, w, zp;
          float scale;
          rn_geom_t g;
          uint32_t off;
          int in_ddr;
        } rn_tensor_t;

        typedef struct {
          int kind, a, c;
          uint32_t off;
        } rn_src_t;

        typedef struct {
          int type, x, x2, y;
          int k, s, n;
          uint32_t w_off, w_len, prm_off, prm_len;
          uint32_t vw, vprm, vplanes, vside;
          int prefetch_next, prefetched, side_cap, nsrc;
          rn_src_t src[RN_MAX_SRC];
          rn_geom_t gsrc;
          int ntaps;
          int8_t tap_src[QC_MAX_TAPS];
          int8_t tap_drow[QC_MAX_TAPS];
          float ra, rb, fixed;
          int32_t a_hi, a_lo, b_hi, b_lo, sa, sb, fq, F, win;
        } rn_op_t;

        typedef struct {
          int nt, nops, input, output;
          uint32_t vtcm_bytes, blob_bytes;
          rn_tensor_t t[RN_MAX_T];
          rn_op_t op[RN_MAX_OPS];
        } rn_model_t;
        #endif
      C
    end
  end
end
