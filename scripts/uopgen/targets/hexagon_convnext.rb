# frozen_string_literal: true
# Looped ConvNeXt V2 (arXiv 2612.37755) as one hand-scheduled call on a v68+ Hexagon cDSP: every activation stays in VTCM, the
# linear layers run on the HMX in fp16 while the HVX threads run everything else, and the two sides overlap across blocks.
#
# plan() lists the work of a run as three static tables, in program order: HVX tasks (claimed in order by the pool's helpers, and by the matrix thread when it has to wait),
# HMX jobs (run in order by the graph thread, which holds the HMX) and DMA loads (weights, DDR -> VTCM, queued in order by the
# graph thread). Dependencies are by index: a task waits for a range of earlier tasks, a count of finished jobs and a count of
# finished loads; a job for the same; a load for a count of finished jobs (its destination is free then). Everything a wait names
# is earlier in program order, so the helpers cannot deadlock.
#
# VTCM. The tables name buffers; vtcm_plan.rb gives them addresses once the tables are complete. By stage s: [:a, s], the input of the
# first linear layer (and of the downsampling into the stage); [:r, s], the outputs of the depthwise convolution (stages 1 and 2), of
# the second linear layer and of the downsampling; [:y, s], the maps with 4C channels; [:plane, s], the feature map; [:blocks, s],
# the map regrouped for the depthwise convolution on the HMX (stages 1 and 2). Beside them the weights, and :bias, the job's bias
# tables. Stages 3 and 4 keep as many weights as there is room for.
#
# Layouts. A "pair" vector holds 32 channels of two horizontally adjacent pixels, channel c in halfwords 2c and 2c + 1: two rows
# of an HMX fp16 tile. Activation tiles hold 32 pixels in raster order (an odd-width map is padded to an even width). A plane
# holds a feature map for the 7x7 depthwise convolution: [channel block][row + 3][phase][pair + 2], phase 0 the pairs (2i, 2i + 1),
# phase 1 the pairs (2i + 1, 2i + 2), so that every tap is one aligned load.
#
# GRN's y * (1 + gamma * nx) is applied to the rows of the second linear layer's weights when a map has more pixels than the
# layer has outputs (stages 1 and 2), to the activations otherwise.
require_relative "dsp_graph"
require_relative "vtcm_plan"

module UopGen
  module HexagonConvNeXt
    class Error < StandardError; end

    VTCM_KB = 7936
    TILE = 2048
    # The runtime maps VTCM with the largest pages that fit: 7936 KB as 4 MB, 3 x 1 MB and 3 x 256 KB (found on a Q8B by single reads
    # over every 256 KB boundary). All of them are multiples of this as long as VTCM_KB is
    PAGE = 256 * 1024
    BIAS = 96 * 256 # the bias tables of the widest matrix
    KEEP_STEP = 65_536
    GROUP = 192 * 1024 # the weights of a streamed stage move in groups of whole output columns up to this size
    RING = 4 # groups in flight in a stage whose weights don't fit
    DW_STEP = [nil, nil, 1, 2].freeze # channel blocks a depthwise convolution task takes
    PIECE = 65_536 # bytes a DMA descriptor copies

    # what a task does; the C side switches on these
    KINDS = %i[stem stem_out norm dw gelu grn scale_w scale_y out down down_out head head_out].each_with_index.to_h.freeze
    Task = Struct.new(:kind, :s, :p, :lo, :hi, :jobs, :loads) # p: up to 6 integers
    Job = Struct.new(:a, :w, :o, :kt, :nt, :nn, :stride, :lo, :hi, :loads, :bias)
    # kt 0: a depthwise convolution's rows with remainder nt in stage nn
    Load = Struct.new(:src, :dst, :bytes, :jobs)
    Ref = VTCMPlan::Ref
    Stage = Struct.new(:c, :ct, :h, :w, :wp, :np, :nv, :t) # nv: pair vectors of a map, t: its row tiles

    def self.stages
      [96, 192, 384, 768].each_with_index.map do |c, s|
        h = 56 >> s
        w = h + (h % 2)
        Stage.new(c, c / 32, h, w, w / 2, h * w, h * w / 2, (h * w + 31) / 32)
      end
    end

    # tables of a run. at: weight name -> byte offset in the blob (tools/hexagon-vision/looped_convnext/export.py)
    class Plan
      attr_reader :tasks, :jobs, :loads, :kept

      # pixels: the input is 8-bit pixels, normalized by the first matrix's weights ("stem8")
      def initialize(depths, repeats, at, stop: nil, pixels: false, limit: VTCM_KB * 1024)
        @depths, @repeats = depths, repeats
        @stem = pixels ? "stem8" : "stem"
        @st = HexagonConvNeXt.stages
        @at = at
        @stop = stop # (for tests: the number of blocks and downsamplings after which the feature map is written out)
        @limit = limit
        @kept = { 2 => 0, 3 => 0 } # bytes of weights that stay in VTCM, by streamed stage
        fits = lambda do |s, n|
          list(@kept.merge(s => n))
          place
        end
        raise Error, "#{limit >> 10} KB of VTCM are not enough" unless fits.call(2, 0)

        @kept.each_key do |s| # the most that fits, to KEEP_STEP
          lo, hi = 0, limit / KEEP_STEP + 1
          lo, hi = fits.call(s, (lo + hi) / 2 * KEEP_STEP) ? [(lo + hi) / 2, hi] : [lo, (lo + hi) / 2] while hi - lo > 1
          @kept[s] = lo * KEEP_STEP
        end
        list(@kept)
        @where = place
        resolve
      end

      # the address of a buffer (nil: this run has none of that name)
      def address(buf) = @where[buf]

      # the tables, with places in buffers instead of addresses
      def list(kept)
        @room = kept
        @tasks, @jobs, @loads = [], [], []
        @sizes = {}
        @steps = 0
        @next_dw = nil
        catch(:stop) do
          stem
          @depths.each_with_index do |d, s|
            down(s) if s.positive?
            weights_for(s, d)
            (names = (0...d).to_a * @repeats[s]).each_with_index { |i, k| block(s, i, names[k + 1] && "s#{s}.#{names[k + 1]}") }
          end
          head
        end
      end

      # a new buffer for weights
      def buffer(name, bytes)
        raise Error, "two buffers named #{name}" if @sizes.key?(name)

        @sizes[name] = bytes
        Ref.new(name, 0)
      end

      def map(name, s) = Ref.new([name, s], 0)

      def map_bytes(name, s)
        st = @st[s]
        tiles = st.t * st.ct
        case name
        when :a then (s.zero? ? 1 : 2) * tiles * TILE
        when :r then [tiles, s < 2 ? 7 * (s.zero? ? 4 : 1) * st.ct * 4 : 0].max * TILE
        when :y then 4 * tiles * TILE
        when :plane then (s < 2 ? st.ct * st.h * st.wp : st.ct * (st.h + 6) * 2 * (st.wp + 4)) * 128
        when :blocks then st.ct * 4 * 13 * (s.zero? ? 6 : 3) * TILE
        end
      end

      # the buffers a task reads or writes: the C side's kernels, by hand
      def touched(k)
        s = k.s
        case k.kind
        when :stem then [[:a, 0]]
        when :stem_out, :out, :down_out then [[:r, s], [:plane, s]] + (s < 2 ? [[:blocks, s]] : [])
        when :norm then s < 2 ? [[:r, s], [:a, s]] : [[:a, s]]
        when :dw then [[:plane, s], [:a, s]]
        when :gelu, :scale_y then [[:y, s]]
        when :grn then []
        when :scale_w then k.p.grep(Ref).map(&:buf)
        when :down then [[:plane, s], [:a, s + 1]]
        when :head then [[:plane, 3], [:a, 3]]
        when :head_out then [k.p[0] == 1 ? [:plane, s] : [:r, 3]]
        else raise Error, "what does #{k.kind} touch?"
        end
      end

      # {buffer => address}, or nil
      def place
        order = VTCMPlan::Order.new(@tasks, @jobs, @loads)
        uses = Hash.new { |h, b| h[b] = [] }
        @tasks.each_with_index { |k, i| touched(k).each { |b| uses[b] << order.task(i) } }
        @jobs.each_with_index { |j, i| [j.a.buf, j.w.buf, j.o.buf, :bias].each { |b| uses[b] << order.job(i) } }
        @loads.each_with_index { |l, i| uses[l.dst.buf] << order.load(i) }
        sizes = uses.to_h { |b, _| [b, b == :bias ? BIAS : @sizes[b] || map_bytes(*b)] }
        VTCMPlan.place(sizes, uses, order, @limit)
      end

      def resolve
        at = ->(x) { x.is_a?(Ref) ? @where.fetch(x.buf) + x.off : x }
        @tasks.each { |k| k.p = k.p.map(&at) }
        @jobs.each { |j| j.a, j.w, j.o = [j.a, j.w, j.o].map(&at) }
        @loads.each { |l| l.dst = at.call(l.dst) }
      end

      def task(kind, s, p, after: nil, jobs: 0, loads: 0)
        lo, hi = after ? [after.first, after.last + 1] : [0, 0]
        @tasks << Task.new(kind, s, p, lo, hi, jobs, loads)
        @tasks.size - 1
      end

      # rows of a map, split into n tasks; blk is given the row range
      def by_rows(h, n)
        n = [n, h].min
        (0...n).map { |i| yield(i * h / n, (i + 1) * h / n) }
      end

      # the output tasks (@out: [task, its rows, its channel blocks]) covering rows a...b (nil: any) of channel blocks c
      def writers(a, b, c = nil)
        ids = @out.select { |(_, y, x)| (!a || (y.begin < b && y.end > a)) && (!c || (x.begin < c.end && x.end > c.begin)) }.map(&:first)
        ids.min..ids.max
      end

      def finish_step(s)
        @steps += 1
        return unless @stop == @steps

        @tasks << Task.new(:head_out, s, [1], @out.first[0], @out.last[0] + 1, 0, 0)
        throw :stop
      end

      # one matrix's column groups [first column, columns] of n columns of kt tiles
      def groups(kt, n)
        g = [GROUP / (kt * TILE), 1].max
        (0...n).step(g).map { |x| [x, [g, n - x].min] }
      end

      # the weights of stage s: everything the stage multiplies by stays in VTCM in stages 1 and 2; in the others some groups stay
      # and the rest go through a ring of RING slots. The next downsampling's weights are part of it. Loads start once every job so
      # far has run: what the stage before used is free then.
      def weights_for(s, d)
        st = @st[s]
        @free = s.zero? ? 0 : @jobs.size
        @slots, @ring, @loaded = {}, nil, {}
        @whole = s < 2
        if @whole
          # one slot each for the depthwise convolution's weights (and, in stage 2, the first linear layer's): the next block's are
          # loaded as soon as this one's have been used, most of a block before they are needed
          n4 = st.ct * 4
          @dw_slot = [buffer("s#{s}.dw", n4 * 21 * TILE), @free]
          @w1_slot = s.zero? ? nil : [buffer("s#{s}.1", st.ct * n4 * TILE), @free]
          @scaled = buffer("s#{s}.scaled", st.ct * n4 * TILE)
          keep = ->(name, x, bytes) { @slots[[name, x]] = buffer([name, x], bytes) }
          keep.call("down#{s + 1}", 0, n4 * @st[s + 1].ct * TILE)
          d.times do |i|
            keep.call("s#{s}.#{i}.1", 0, st.ct * n4 * TILE) if s.zero?
            (0...st.ct).step(scale_step(s)) { |x| keep.call("s#{s}.#{i}.2", x, scale_step(s) * n4 * TILE) }
          end
          return
        end
        room = @room.fetch(s)
        use = d.times.flat_map { |i| [["s#{s}.#{i}.1", st.ct, st.ct * 4], ["s#{s}.#{i}.2", st.ct * 4, st.ct]] }
        all = use.flat_map { |(name, kt, n)| groups(kt, n).map { |(x, k)| [[name, x], k * kt * TILE] } }
        total = all.sum(&:last)
        seen = kept = 0
        all.each do |(key, bytes)| # those that stay, spread evenly, so that the engine always has the next ones to fetch
          seen += bytes
          next if (kept + bytes) * total > seen * room || kept + bytes > room

          @slots[key] = buffer(key, bytes)
          kept += bytes
        end
        @ring = Array.new(RING) { |i| [buffer("s#{s}.ring#{i}", GROUP), @free] } # [place, free once this many jobs have run]
        @turn = 0
      end

      # columns of the second linear layer's weights a scaling task takes (and a load brings)
      def scale_step(s) = s.zero? ? 1 : 2

      # what a slot holds is loaded anew for each use; its one reader is the job about to be listed, or the `jobs` ones
      def through(slot, src, bytes, jobs)
        n = load(src, slot[0], bytes, slot[1])
        slot[1] = @jobs.size + jobs
        [slot[0], n]
      end

      # [place, loads that must be done] of columns x...x + k of a matrix; the load is listed when the group isn't there yet
      def weight(name, kt, x, k)
        src, bytes = @at.fetch("#{name}.w") + x * kt * TILE, k * kt * TILE
        if (dst = @slots[[name, x]])
          return [dst, @loaded[[name, x]] ||= load(src, dst, bytes, @free)]
        end
        @turn += 1
        through(@ring[(@turn - 1) % RING], src, bytes, 1)
      end

      def load(src, dst, bytes, jobs)
        # queued in order: a load is not queued before the one ahead of it
        jobs = [jobs, @loads.last&.jobs || 0].max
        @loads << Load.new(src, dst, bytes, jobs)
        @loads.size
      end

      # A [t][kt] @ W[n][kt] -> O[t][n], row tiles first when the weights stay (rows: tiles a job), else column groups first
      def matmul(name, a, kt, o, t, n, rows, whole: @whole, scaled: nil)
        first = @jobs.size
        if whole
          w, l = scaled ? [scaled, 0] : yield(nil)
          (0...t).step(rows).map do |i|
            k = [rows, t - i].min
            lo, hi = yield(i, k, 0, n)
            @jobs << Job.new(a + i * kt * TILE, w, o + i * n * TILE, kt, k, n, n, lo, hi, l, @at.fetch("#{name}.b"))
            [i, k, 0, n, @jobs.size]
          end
        else
          groups(kt, n).map do |(x, k)|
            w, l = weight(name, kt, x, k)
            lo, hi = yield(0, t, x, k)
            @jobs << Job.new(a, w, o + x * TILE, kt, t, k, n, lo, hi, l, @at.fetch("#{name}.b") + x * 256)
            [0, t, x, k, @jobs.size]
          end
        end.tap { raise Error, name if @jobs.size == first }
      end

      def range(ids) = [ids.min, ids.max + 1]

      # the tasks that turn matrix outputs into the next plane, by rows: rows a...b need the row tiles they touch
      def outputs(kind, s, js, n)
        st = @st[s]
        @out = by_rows(st.h, n) do |a, b|
          last = (b * st.w - 1) / 32
          need = js.select { |(i, _, _, _, _)| i <= last }.map(&:last).max
          [task(kind, s, [a, b, 0, st.ct], jobs: need), a...b, 0...st.ct]
        end
      end

      def stem
        st = @st[0]
        w = buffer("stem", 6 * TILE)
        l = load(@at.fetch("#{@stem}.w"), w, 6 * TILE, 0)
        ids = by_rows(st.h, 8) { |a, b| [task(:stem, 0, [a, b]), a, b] }
        js = (0...st.t).step(14).map do |i|
          rows = [i * 32 / st.w, [(i + 14) * 32, st.np].min]
          need = ids.select { |(_, a, b)| a * st.w < rows[1] && b * st.w > i * 32 }.map(&:first)
          @jobs << Job.new(map(:a, 0) + i * 2 * TILE, w, map(:r, 0) + i * 3 * TILE, 2, 14, 3, 3, *range(need), l, @at.fetch("#{@stem}.b"))
          [i, 14, 0, 3, @jobs.size]
        end
        outputs(:stem_out, 0, js, 8)
        finish_step(0)
      end

      # The rows of the maps of stages 1 and 2 are taken in the order 0, 7, 14, ..., 1, 8, ... (row_of in the C side) in every
      # tile: the depthwise convolution makes the rows with one remainder at a time, from the whole map.
      #
      # In stages 3 and 4 the second linear layer goes column by column (its weights are streamed), and so do the residual and the
      # next block's depthwise convolution (following: its name, nil after a stage's last block): only the LayerNorm after them mixes
      # channels.
      def block(s, i, following)
        st = @st[s]
        q = "s#{s}.#{i}"
        c4 = st.ct * 4
        if s < 2
          w, l = through(@dw_slot, @at.fetch("#{q}.dw.w"), c4 * 21 * TILE, 7)
          from = writers(nil, nil)
          7.times do |y|
            @jobs << Job.new(map(:blocks, s), w, map(:r, s) + y * (s.zero? ? 4 : 1) * c4 * TILE, 0, y, s, c4, from.min, from.max + 1, l, @at.fetch("#{q}.dw.b"))
          end
          n = st.h / 7
          rows = 7.times.flat_map do |y|
            (s.zero? ? [[0, 4], [4, 8]] : [[0, 4]]).map { |(a, b)| [task(:norm, s, [y * n + a, y * n + b], jobs: @jobs.size - 6 + y), y * n + a, y * n + b] }
          end
        else
          dw = @next_dw || (0...st.ct).step(DW_STEP[s]).map { |c| depthwise(s, c, q) }
          rows = by_rows(st.h, 7) { |a, b| [task(:norm, s, [a, b], after: dw.min..dw.max), a, b] }
        end
        js = matmul("#{q}.1", map(:a, s), st.ct, map(:y, s), st.t, c4, s.zero? ? 7 : 5) do |t, k, _, _|
          next (s.zero? ? weight("#{q}.1", st.ct, 0, c4) : through(@w1_slot, @at.fetch("#{q}.1.w"), st.ct * c4 * TILE, 5)) unless t

          range(rows.select { |(_, a, b)| a * st.w < (t + k) * 32 && b * st.w > t * 32 }.map(&:first))
        end
        # each task's square sums go to its own row of the table: tasks over the same channels, different pixels
        g = js.each_with_index.flat_map do |(t, k, x, n, done), i1|
          part = [n, @whole ? 12 : 8].min
          (x...x + n).step(part).map do |y|
            task(:gelu, s, [t, k, y, [part, x + n - y].min, @whole ? i1 : 0], jobs: done)
          end
        end
        parts = @whole ? js.size : 1
        grn = task(:grn, s, [parts, @at.fetch("#{q}.gamma")], after: g.min..g.max)
        w2 = "#{q}.2"
        if s < 2
          k = scale_step(s)
          sc = (0...st.ct).step(k).map do |x|
            w, l = weight(w2, c4, x, k)
            task(:scale_w, s, [k, w, @scaled + x * c4 * TILE], after: grn..grn, loads: l)
          end
          js = matmul(w2, map(:y, s), c4, map(:r, s), st.t, st.ct, s.zero? ? 7 : 5, scaled: @scaled) { range(sc) }
          outputs(:out, s, js, [8, 7][s])
        else
          sc = (0...c4).step(c4 / 6).map { |x| task(:scale_y, s, [x, c4 / 6, @at.fetch("#{q}.gamma")], after: grn..grn) }
          js = matmul(w2, map(:y, s), c4, map(:r, s), st.t, st.ct, st.t) { range(sc) }
          @out = []
          @next_dw = following && []
          js.each do |(_, _, x, k, done)|
            @out << [task(:out, s, [0, st.h, x, x + k], jobs: done), 0...st.h, x...x + k]
            next unless following

            (c = @next_dw.size * DW_STEP[s]) + DW_STEP[s] <= x + k ? @next_dw << depthwise(s, c, following) : break while true
          end
        end
        finish_step(s)
      end

      # the depthwise convolution of stages 3 and 4 for DW_STEP channel blocks from c on
      def depthwise(s, c, name)
        task(:dw, s, [c, c + DW_STEP[s], @at.fetch("#{name}.dw")], after: writers(nil, nil, c...c + DW_STEP[s]))
      end

      def down(s)
        from, st = @st[s - 1], @st[s]
        kt = from.ct * 4
        ids = by_rows(st.h, 7) { |a, b| [task(:down, s - 1, [a, b], after: s < 3 ? writers(nil, nil) : writers(2 * a, 2 * b)), a, b] }
        js = matmul("down#{s}", map(:a, s), kt, map(:r, s), st.t, st.ct, 5) do |t, k, _, _|
          next weight("down#{s}", kt, 0, st.ct) unless t

          range(ids.select { |(_, a, b)| a * st.w < (t + k) * 32 && b * st.w > t * 32 }.map(&:first))
        end
        outputs(:down_out, s, js, 7)
        finish_step(s)
      end

      def head
        st = @st[3]
        h = task(:head, 3, [], after: writers(0, st.h))
        js = matmul("head", map(:a, 3), st.ct, map(:r, 3), 1, 32, 1, whole: false) { [h, h + 1] }
        task(:head_out, 3, [0], jobs: js.last.last)
      end
    end

    # GELU(x) = max(x, 0) - b(|x|) with b(a) = a * erfc(a / sqrt 2) / 2, which is below 2.1e-4 past 3.875 (taken as 0 there): 16
    # quadratics around 0, 0.25, ..., 3.75, in units of 2^-17, through three Chebyshev nodes each; f in [-1, 1) is the distance from
    # the segment's middle over 0.125. The first has b(0) = 0 exactly and only f >= 0. None goes below 0.
    def self.gelu_tables
      b = ->(a) { a * Math.erfc(a / Math.sqrt(2)) / 2 * 131_072 }
      x = Math.sqrt(3) / 2
      c = Array.new(16) do |i|
        if i.zero?
          u, v = [0.5, 0.93].map { |f| b.call(0.125 * f) / f }
          k = (v - u) / 0.43
          next [0, (u - 0.5 * k).round, k.round]
        end
        lo, mid, hi = [-x, 0, x].map { |f| b.call(0.25 * i + 0.125 * f) }
        [mid, (hi - lo) / (2 * x), (hi + lo - 2 * mid) / (2 * x * x)].map(&:round)
      end
      c.transpose
    end

    def self.tables(plan)
      row = ->(xs) { "{#{xs.join(",")}}" }
      t = plan.tasks.map { |k| row.call([KINDS.fetch(k.kind), k.s, k.lo, k.hi, k.jobs, k.loads, row.call(k.p + [0] * (6 - k.p.size))]) }
      j = plan.jobs.map { |x| row.call(x.to_a) }
      l = plan.loads.map { |x| row.call(x.to_a) }
      <<~C
        #define NTASK #{t.size}
        #define NJOB #{j.size}
        #define NLOAD #{l.size}
        #define NDESC #{plan.loads.sum { |x| (x.bytes + PIECE - 1) / PIECE }}
        static const task_t TASK[NTASK] = {#{t.join(",\n")}};
        static const job_t JOB[NJOB] = {#{j.join(",\n")}};
        static const load_t LOAD[NLOAD] = {#{l.join(",\n")}};
      C
    end

    def self.source(plan, stem_gain, stem_offset, trace: false, pixels: false)
      st = stages
      lut = gelu_tables.map { |c| "{#{Array.new(64) { |i| i.even? && i < 32 ? c[i / 2] : 0 }.join(",")}}" }
      cases = KINDS.map { |k, v| "#define K_#{k.to_s.upcase} #{v}" }.join("\n")
      <<~C + TYPES + tables(plan) + KERNELS + <<~D
        #include <stdint.h>
        #include <string.h>
        #include <hexagon_types.h>
        #include <hexagon_protos.h>
        #include <hvx_hexagon_protos.h>
        #define TRACE #{trace ? 1 : 0}
        #define PIXELS #{pixels ? 1 : 0}
        #define BIAS_AT #{plan.address(:bias)}
        #define PIECE #{PIECE}
        #define PAGE #{PAGE}
        #define STEM_GAIN #{stem_gain}
        #define STEM_OFFSET #{stem_offset}
        #{{ PLANE_AT: :plane, BLOCKS_AT: :blocks, A_AT: :a, R_AT: :r, Y_AT: :y }.map { |k, v| "static const int #{k}[4] = {#{(0..3).map { |i| plan.address([v, i]) || 0 }.join(",")}};" }.join("\n")}
        static const int CT[4] = {#{st.map(&:ct).join(",")}}, H[4] = {#{st.map(&:h).join(",")}}, WP[4] = {#{st.map(&:wp).join(",")}};
        static const int NV[4] = {#{st.map(&:nv).join(",")}};
        static const int16_t GELU[3][64] __attribute__((aligned(128))) = {#{lut.join(",")}};
        #{cases}
      C
        static void run_task(const task_t* t) {
          const int s = t->s; const int* p = t->p;
          switch (t->kind) {
            case K_STEM: stem(p[0], p[1]); break;
            case K_STEM_OUT: plane_out(0, p[0], p[1], 0, CT[0], 1); break;
            case K_NORM: if (s == 0) norm_rows(0, p[0], p[1]); else if (s == 1) norm_rows(1, p[0], p[1]); else if (s == 2) norm_after(2, p[0], p[1]); else norm_after(3, p[0], p[1]); break;
            case K_DW: if (s == 2) dw(2, p[0], p[1], p[2]); else dw(3, p[0], p[1], p[2]); break;
            case K_GELU: gelu(s, p[0], p[1], p[2], p[3], p[4]); break;
            case K_GRN: grn(s, p[0], p[1]); break;
            case K_SCALE_W: scale_w(s, p[0], p[1], p[2]); break;
            case K_SCALE_Y: scale_y(s, p[0], p[1], p[2]); break;
            case K_OUT: #{(0..3).map { |s| "#{"else " if s.positive?}if (s == #{s}) plane_out(#{s}, p[0], p[1], p[2], p[3], 0);" }.join(" ")} break;
            case K_DOWN: down(s, p[0], p[1]); break;
            case K_DOWN_OUT: plane_out(s, p[0], p[1], 0, CT[s], 2); break;
            case K_HEAD: head(); break;
            case K_HEAD_OUT: if (p[0]) dump_plane(s); else head_out(); break;
          }
        }
      D
    end

    TYPES = <<~'C'
      #define INL static inline __attribute__((always_inline))
      typedef HVX_Vector V;
      typedef HVX_VectorPair W2;
      typedef HVX_Vector __attribute__((aligned(4))) UV;
      typedef struct { int kind, s, lo, hi, jobs, loads, p[6]; } task_t;
      typedef struct { int a, w, o, kt, nt, nn, stride, lo, hi, loads, bias; } job_t;
      typedef struct { int src, dst, bytes, jobs; } load_t;
      typedef struct desc { struct desc* next; unsigned ctl; const void* src; void* dst; } __attribute__((aligned(32))) desc_t;
    C

    KERNELS = <<~'C'
      extern unsigned char* __hmx_vtcm;
      int g_pool_size(void);
      void g_pool_run(void (*f)(unsigned char**, int), unsigned char** R, int n, void (*h)(unsigned char**), unsigned char** hR);
      static unsigned char* vt;             /* VTCM */
      static const unsigned char* wt;       /* the weights in DDR */
      #if PIXELS
      typedef uint8_t pixel_t;              /* 0 .. 255 */
      #else
      typedef float pixel_t;                /* normalized */
      #endif
      static const pixel_t* image;
      static float* result;
      static V acc[20][96];                 /* GRN: [part of the map][channel block], sums of squares */
      static V factor[24];                  /* GRN: 1 + gamma * nx, a value per channel in two halfwords (stages 1 and 2) */
      static float grn_inv;                 /* GRN: 1 / the mean of the channels' norms */
      static volatile unsigned char done[NTASK];
      static volatile int jobs_done;
      static int next_task;
      static desc_t D[NDESC];
      static int last_desc[NLOAD];
      static volatile int queued;           /* loads handed to the DMA engine */
      static unsigned trace_t[NTASK][2], trace_j[NJOB][2];
      INL unsigned ticks(void) { unsigned long long t; __asm__ volatile("%0 = c31:30" : "=r"(t)); return (unsigned)t; }

      INL V splat(float x) { int i; memcpy(&i, &x, 4); return Q6_V_vsplat_R(i); }
      INL V add_hf(V a, V b) { return Q6_Vhf_vadd_VhfVhf(a, b); }
      INL V sf(V q) { return Q6_Vsf_equals_Vqf32(q); }
      INL V mul_sf(V a, V b) { return sf(Q6_Vqf32_vmpy_VsfVsf(a, b)); }
      INL V sub_sf(V a, V b) { return sf(Q6_Vqf32_vsub_VsfVsf(a, b)); }
      INL V add_sf(V a, V b) { return sf(Q6_Vqf32_vadd_VsfVsf(a, b)); }
      /* two fp32 vectors -> fp16, a's lanes in the even halfwords and b's in the odd ones */
      INL V hf_of(V a, V b) { const V z = Q6_V_vzero(); return Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(Q6_Vqf32_vadd_VsfVsf(b, z), Q6_Vqf32_vadd_VsfVsf(a, z))); }
      /* 1 / sqrt(x), x > 0 */
      INL V rsqrt(V x) {
        V y = Q6_Vw_vsub_VwVw(Q6_V_vsplat_R(0x5F3759DF), Q6_Vuw_vlsr_VuwR(x, 1));
        const V h = mul_sf(x, splat(0.5f));
        for (int i = 0; i < 2; i++) y = mul_sf(y, sub_sf(splat(1.5f), mul_sf(h, mul_sf(y, y))));
        return y;
      }
      /* the sums of a's and of b's neighbours: [a0+a1, a2+a3, ..., b0+b1, ...], qf32 */
      INL V merge(V a, V b) { W2 d = Q6_W_vdeal_VVR(b, a, -4); return Q6_Vqf32_vadd_Vqf32Vqf32(Q6_V_lo_W(d), Q6_V_hi_W(d)); }

      /* the same for neighbouring pairs of words */
      INL V merge2(V a, V b) { W2 d = Q6_W_vdeal_VVR(b, a, -8); return Q6_Vqf32_vadd_Vqf32Vqf32(Q6_V_lo_W(d), Q6_V_hi_W(d)); }

      /* VTCM beside a busy HMX: a thread that turns to it after computing waits some 60 cycles, for one vector or for a hundred. So the
       * kernels read everything a step needs at once, compute in cached memory, and write everything at once. n: a multiple of 4 */
      INL void burst(V* restrict o, const V* restrict a, int n) {
        for (int i = 0; i < n; i += 4) { const V p = a[i], q = a[i + 1], r = a[i + 2], s = a[i + 3]; o[i] = p; o[i + 1] = q; o[i + 2] = r; o[i + 3] = s; }
      }

      /* a map's row in the order its tiles take them */
      INL int row_of(int s, int r) { const int n = H[s] / 7; return s < 2 ? r % n * 7 + r / n : r; }
      INL V* plane(int s, int c, int y, int phase) {  /* the row's pair 0; rows -3 .. H + 2, pairs -2 .. WP + 1 (stages 1, 2: no edges) */
        if (s < 2) return (V*)(vt + PLANE_AT[s]) + (size_t)(c * H[s] + y) * WP[s];
        const int n = WP[s] + 4;
        return (V*)(vt + PLANE_AT[s]) + (size_t)((c * (H[s] + 6) + y + 3) * 2 + phase) * n + 2;
      }
      INL V* tile_row(int base, int ct, int c, int q) { return (V*)(vt + base) + (size_t)((q >> 4) * ct + c) * 16 + (q & 15); }

      /* LayerNorm's mean and 1 / deviation of every pixel of a row t[ct][wp] of pair vectors, as fp16 pairs a vector can splat */
      INL void row_stats(const V* t, int ct, int wp, int* mean, int* scale) {
        V f[32];
        const V one = Q6_Vh_vsplat_R(0x3C00), inv = splat(1.0f / (32 * ct)), eps = splat(1e-6f);
        for (int x = 0; x < wp; x += 2) {
          const int two = x + 1 < wp;
          V s0 = Q6_V_vzero(), q0 = s0, s1 = s0, q1 = s0;  /* words: pixel 0, pixel 1, pixel 0, ... */
          const V* p = t + x;
          for (int c = 0; c < ct; c += 2, p += 2 * wp) {
            const int last = c + 1 == ct;
            /* two channel blocks' halfwords alternating: a pixel's values side by side, for the dot products */
            const W2 a = Q6_W_vshuff_VVR(last ? Q6_V_vzero() : p[wp], p[0], -2), b = Q6_W_vshuff_VVR(last ? Q6_V_vzero() : p[wp + two], p[two], -2);
            s0 = Q6_Vsf_vdmpyacc_VsfVhfVhf(s0, Q6_V_lo_W(a), one); s1 = Q6_Vsf_vdmpyacc_VsfVhfVhf(s1, Q6_V_lo_W(b), one);
            q0 = Q6_Vsf_vdmpyacc_VsfVhfVhf(q0, Q6_V_lo_W(a), Q6_V_lo_W(a)); q1 = Q6_Vsf_vdmpyacc_VsfVhfVhf(q1, Q6_V_lo_W(b), Q6_V_lo_W(b));
            s0 = Q6_Vsf_vdmpyacc_VsfVhfVhf(s0, Q6_V_hi_W(a), one); s1 = Q6_Vsf_vdmpyacc_VsfVhfVhf(s1, Q6_V_hi_W(b), one);
            q0 = Q6_Vsf_vdmpyacc_VsfVhfVhf(q0, Q6_V_hi_W(a), Q6_V_hi_W(a)); q1 = Q6_Vsf_vdmpyacc_VsfVhfVhf(q1, Q6_V_hi_W(b), Q6_V_hi_W(b));
          }
          const W2 d = Q6_W_vdeal_VVR(q0, s0, -8), e = Q6_W_vdeal_VVR(q1, s1, -8);
          f[x] = Q6_Vqf32_vadd_VsfVsf(Q6_V_lo_W(d), Q6_V_hi_W(d));  /* 8 times the two sums, 8 times the two sums of squares */
          if (two) f[x + 1] = Q6_Vqf32_vadd_VsfVsf(Q6_V_lo_W(e), Q6_V_hi_W(e));
        }
        for (int x = wp; x < ((wp + 3) & ~3); x++) f[x] = Q6_V_vzero();
        for (int x = 0; x < wp; x += 4) {  /* 4 pairs: [pair][sum 0, sum 1, squares 0, squares 1], twice */
          V u = merge2(merge2(f[x], f[x + 1]), merge2(f[x + 2], f[x + 3]));
          u = merge2(u, u);
          u = sf(u);
          W2 d = Q6_W_vdeal_VVR(u, u, -8);  /* the sums (words 0, 1 of each 4) and the squares (2, 3) apart */
          V mu = mul_sf(Q6_V_lo_W(d), inv), sq = mul_sf(Q6_V_hi_W(d), inv);
          V var = add_sf(sub_sf(sq, mul_sf(mu, mu)), eps);
          var = Q6_Vsf_vmax_VsfVsf(var, eps);
          V rs = rsqrt(var);
          W2 pm = Q6_W_vdeal_VVR(mu, mu, -4), pr = Q6_W_vdeal_VVR(rs, rs, -4);  /* pixel 0s, pixel 1s */
          *(UV*)(mean + x) = hf_of(Q6_V_lo_W(pm), Q6_V_hi_W(pm)); *(UV*)(scale + x) = hf_of(Q6_V_lo_W(pr), Q6_V_hi_W(pr));  /* (4 words count) */
        }
      }
      INL V normed(V v, int mean, int scale) {
        return Q6_Vhf_vmpy_VhfVhf(Q6_Vhf_vsub_VhfVhf(v, Q6_V_vsplat_R(mean)), Q6_V_vsplat_R(scale));
      }

      /* where row r's pairs are in a map's tiles: vector offsets from the first tile of a channel block */
      INL void row_offsets(int* at, int ct, int wp, int r) { for (int x = 0; x < wp; x++) { const int q = r * wp + x; at[x] = (q >> 4) * ct * 16 + (q & 15); } }
      /* the row t[ct][wp], normalized, into tiles */
      INL void normed_row(V* to, const V* t, int ct, int wp, const int* at, const int* mean, const int* scale) {
        for (int x = 0; x < wp; x += 2) {
          const int two = x + 1 < wp;
          const V m0 = Q6_V_vsplat_R(mean[x]), m1 = Q6_V_vsplat_R(mean[x + two]), s0 = Q6_V_vsplat_R(scale[x]), s1 = Q6_V_vsplat_R(scale[x + two]);
          const V* p = t + x; V *o = to + at[x], *q = to + at[x + two];
          for (int c = 0; c < ct; c++, p += wp, o += 16, q += 16) {
            const V a = Q6_Vhf_vsub_VhfVhf(p[0], m0), b = Q6_Vhf_vsub_VhfVhf(p[two], m1);
            *o = Q6_Vhf_vmpy_VhfVhf(a, s0); *q = Q6_Vhf_vmpy_VhfVhf(b, s1);
          }
        }
      }

      /* n outputs of a 7x7 depthwise convolution: r0 / r1 the 7 rows' pairs of phase 0 / 1, w 49 taps and the bias */
      INL void taps(V* o, const V* const* r0, const V* const* r1, const V* w, int x, const int n) {
        V a[4];
        for (int i = 0; i < n; i++) a[i] = Q6_Vqf16_vadd_VhfVhf(w[49], Q6_V_vzero());
        for (int y = 0; y < 7; y++) {
          const V *e = r0[y] + x, *d = r1[y] + x, *k = w + 7 * y;
          #define TAP(j, p) { const V c = k[j]; for (int i = 0; i < n; i++) a[i] = Q6_Vqf16_vadd_Vqf16Vqf16(a[i], Q6_Vqf16_vmpy_VhfVhf((p)[i], c)); }
          TAP(0, d - 2) TAP(1, e - 1) TAP(2, d - 1) TAP(3, e) TAP(4, d) TAP(5, e + 1) TAP(6, d + 1)
          #undef TAP
        }
        for (int i = 0; i < n; i++) o[i] = Q6_Vhf_equals_Vqf16(a[i]);
      }
      /* stages 3 and 4: the depthwise convolution of channel blocks c0 .. c1, into the tiles LayerNorm then works on in place */
      INL void dw(const int s, int c0, int c1, int w_at) {
        const int ct = CT[s], wp = WP[s];
        for (int c = c0; c < c1; c++) {
          V o[7 * 16];
          const V* w = (const V*)(wt + w_at) + c * 50;
          for (int y = 0; y < H[s]; y++) {
            const V *r0[7], *r1[7];
            for (int i = 0; i < 7; i++) r0[i] = plane(s, c, y + i - 3, 0), r1[i] = plane(s, c, y + i - 3, 1);
            int x = 0;
            for (; x + 4 <= wp; x += 4) taps(o + y * wp + x, r0, r1, w, x, 4);
            if ((wp & 3) == 3) taps(o + y * wp + x, r0, r1, w, x, 3);
          }
          for (int q = 0; q < NV[s]; q += 16) burst(tile_row(A_AT[s], ct, c, q), o + q, 16);
        }
      }
      /* LayerNorm (its gain and bias are in the linear layer's weights) of rows y0 .. y1 */
      INL void norm_after(const int s, int y0, int y1) {
        const int ct = CT[s], wp = WP[s];
        V t[24 * 7]; int mean[64], scale[64], at[32];
        for (int y = y0; y < y1; y++) {
          for (int c = 0; c < ct; c++) for (int x = 0; x < wp; x++) t[c * wp + x] = *tile_row(A_AT[s], ct, c, y * wp + x);
          row_stats(t, ct, wp, mean, scale);
          row_offsets(at, ct, wp, y);
          normed_row((V*)(vt + A_AT[s]), t, ct, wp, at, mean, scale);
        }
      }

      /* Stages 1 and 2: the 7x7 depthwise convolution as matrix products. A lane is one of 8 channels x 4 horizontal pixels (a
       * block), a tile's 32 rows are blocks 7 rows and STEP blocks apart, NB to a row, so that a tile shifted by up to 3 rows or one
       * block is another tile, and an output tile is the sum of 7 x 3 products. Tile [group][row -3 .. 9][block -1 .. ANCHORS] */
      INL int step_of(int s) { return s ? 1 : 4; }
      INL int anchors(int s) { return s ? 1 : 4; }
      INL int per_row(int s) { return s ? 8 : 4; }
      INL V* block_tile(int s, int g, int y, int b) { return (V*)(vt + BLOCKS_AT[s]) + (size_t)((g * 13 + y + 3) * (anchors(s) + 2) + b + 1) * 16; }
      /* channel block c of row y of the map (x: its pairs, two zero pairs before them and ten after) into the tiles that hold it */
      INL void spread(const int s, int c, int y, const V* x) {
        const int half = per_row(s) / 2, n = H[s] / 7, st = step_of(s), g = 13 * (anchors(s) + 2) * 16;
        V *to[2], *o;
        int m = 0;
        for (int k = 0; k < n; k++) { const int a = y - 7 * k; if (a >= -3 && a <= 9) to[m++] = block_tile(s, 4 * c, a, -1) + k * half; }
        if (m == 1) to[1] = to[0];
        for (int b = -1; b <= anchors(s); b++, to[0] += 16, to[1] += 16)
          for (int i = 0; i < half; i++) {
            const V *p = x + 2 * (b + st * 2 * i), *q = p + 2 * st;
            const W2 d = Q6_W_vshuff_VVR(p[1], p[0], -4), e = Q6_W_vshuff_VVR(q[1], q[0], -4);
            const W2 lo = Q6_W_vshuff_VVR(Q6_V_lo_W(e), Q6_V_lo_W(d), -2), hi = Q6_W_vshuff_VVR(Q6_V_hi_W(e), Q6_V_hi_W(d), -2);
            for (int k = 0; k < m; k++) {
              o = to[k] + i;
              o[0] = Q6_V_lo_W(lo); o[g] = Q6_V_hi_W(lo); o[2 * g] = Q6_V_lo_W(hi); o[3 * g] = Q6_V_hi_W(hi);
            }
          }
      }
      /* the rows above and below the map in those tiles: zeros, once a stage */
      static void clear_blocks(int s) {
        const int half = per_row(s) / 2, last = (H[s] / 7 - 1) * half;
        for (int g = 0; g < CT[s] * 4; g++) for (int b = -1; b <= anchors(s); b++) for (int i = 0; i < 3; i++) for (int m = 0; m < half; m++)
          block_tile(s, g, -3 + i, b)[m] = block_tile(s, g, 7 + i, b)[last + m] = Q6_V_vzero();
      }
      /* the convolution's output back to pairs, and LayerNorm: the rows r0 .. r1 of the tile order, all of one remainder */
      INL void norm_rows(const int s, int r0, int r1) {
        const int ct = CT[s], wp = WP[s], n = H[s] / 7, nb = per_row(s);
        V t[6 * 14], l[36]; int mean[64], scale[64];
        for (int r = r0; r < r1; r++) {
          const int a = r / n, k = r % n;
          for (int c = 0; c < ct; c++) {
            const V* o = (const V*)(vt + R_AT[s]) + (size_t)(a * anchors(s) * ct * 4 + 4 * c) * 16 + k * nb / 2;
            for (int b = 0; b < anchors(s); b++, o += ct * 4 * 16)
              for (int m = 0; m < nb / 2; m++) {
                V* x = l + 2 * (b + step_of(s) * 2 * m);
                const W2 lo = Q6_W_vdeal_VVR(o[m + 16], o[m], -2), hi = Q6_W_vdeal_VVR(o[m + 48], o[m + 32], -2);
                const W2 d = Q6_W_vdeal_VVR(Q6_V_lo_W(hi), Q6_V_lo_W(lo), -4), e = Q6_W_vdeal_VVR(Q6_V_hi_W(hi), Q6_V_hi_W(lo), -4);
                x[0] = Q6_V_lo_W(d); x[1] = Q6_V_hi_W(d);
                x[2 * step_of(s)] = Q6_V_lo_W(e); x[2 * step_of(s) + 1] = Q6_V_hi_W(e);
              }
            for (int x = 0; x < wp; x += 2) { const V u = l[x], v = l[x + 1]; t[c * wp + x] = u; t[c * wp + x + 1] = v; }
          }
          row_stats(t, ct, wp, mean, scale);
          int at[32];
          row_offsets(at, ct, wp, r);
          normed_row((V*)(vt + A_AT[s]), t, ct, wp, at, mean, scale);
        }
      }

      INL V root(V x) { x = Q6_Vsf_vmax_VsfVsf(x, splat(1e-20f)); return mul_sf(x, rsqrt(x)); }
      INL V factor_of(V g, V gamma) { const V f = add_sf(mul_sf(mul_sf(g, splat(grn_inv)), gamma), splat(1.0f)); return hf_of(f, f); }
      /* GELU of n = 4 or 2 vectors, and their squares added to sum (statement by statement: one vector alone waits for its own
       * latencies). A table lookup takes a byte for each lane of two vectors */
      INL void gelu_step(V* restrict y, V* sum, const V k0, const V k1, const V k2, const int n) {
        const V top = Q6_Vh_vsplat_R(0x43FF), up = Q6_Vh_vsplat_R(13 << 10), down = Q6_Vh_vsplat_R(17 << 10), absm = Q6_Vh_vsplat_R(0x7FFF), zero = Q6_V_vzero();
        V x[4], q[4], g[4], f[4], r[4], h[4];
        #define EACH(e) for (int j = 0; j < n; j++) { e }
        #define PAIR(e) for (int j = 0; j < n; j += 2) { e }
        #define LOOKUP(to, k) PAIR(const W2 l = Q6_Wh_vlut16_VbVhR(g[j], k, 0); to[j] = Q6_V_lo_W(l); to[j + 1] = Q6_V_hi_W(l);)
        EACH(x[j] = y[j];)
        EACH(q[j] = Q6_Vh_vmin_VhVh(Q6_V_vand_VV(x[j], absm), top);)      /* |x| below 4 */
        EACH(q[j] = Q6_Vh_vcvt_Vhf(Q6_Vh_vadd_VhVh(q[j], up));)           /* in units of 2^-13 */
        PAIR(g[j] = Q6_Vb_vadd_VbVb(Q6_Vb_vshuffo_VbVb(q[j + 1], q[j]), Q6_Vb_vsplat_R(4));)
        PAIR(g[j] = Q6_Vub_vlsr_VubR(g[j], 3);)                           /* the segment: 16 (past 3.875) has no entry, a lookup gives 0 */
        EACH(f[j] = Q6_Vh_vasl_VhR(q[j], 5);)                             /* the distance from its middle */
        LOOKUP(r, k2)
        EACH(r[j] = Q6_Vh_vmpy_VhVh_s1_rnd_sat(f[j], r[j]);)
        LOOKUP(h, k1)
        EACH(r[j] = Q6_Vh_vadd_VhVh(r[j], h[j]);)
        EACH(r[j] = Q6_Vh_vmpy_VhVh_s1_rnd_sat(f[j], r[j]);)
        LOOKUP(h, k0)
        EACH(r[j] = Q6_Vh_vadd_VhVh(r[j], h[j]);)
        EACH(r[j] = Q6_Vuh_vsub_VuhVuh_sat(Q6_Vhf_vcvt_Vh(r[j]), down);)  /* times 2^-17: below 4 units, 0 */
        EACH(r[j] = Q6_Vhf_vsub_VhfVhf(Q6_Vh_vmax_VhVh(x[j], zero), r[j]);)
        EACH(y[j] = r[j];)
        EACH(sum[j] = Q6_Vsf_vdmpyacc_VsfVhfVhf(sum[j], r[j], r[j]);)
        #undef LOOKUP
        #undef PAIR
        #undef EACH
      }
      /* the first linear layer's outputs: GELU, and the sums of squares for GRN; row tiles t0 .., channel blocks n0 .. */
      static void gelu(int s, int t0, int nt, int n0, int nn, int part) {
        const V k0 = *(const V*)GELU[0], k1 = *(const V*)GELU[1], k2 = *(const V*)GELU[2], even = Q6_V_vsplat_R(0xFFFF);
        for (int n = n0; n < n0 + nn; n++) {
          V sum[4], b[7 * 16];
          for (int j = 0; j < 4; j++) sum[j] = Q6_V_vzero();
          for (int t = t0; t < t0 + nt; t++) burst(b + (t - t0) * 16, (V*)(vt + Y_AT[s]) + (size_t)(t * CT[s] * 4 + n) * 16, 16);
          for (int t = t0; t < t0 + nt; t++) {
            V* const y = b + (t - t0) * 16;
            const int nv = NV[s] - t * 16 < 16 ? NV[s] - t * 16 : 16;
            if (s == 3)  /* the padding column: far below 0, where GELU is 0 */
              for (int i = 3; i < nv; i += 4) y[i] = Q6_V_vor_VV(Q6_V_vand_VV(y[i], even), Q6_V_vsplat_R((int)0xD0000000u));
            int i = 0;
            for (; i + 4 <= nv; i += 4) gelu_step(y + i, sum, k0, k1, k2, 4);
            if (i < nv) gelu_step(y + i, sum, k0, k1, k2, 2);
          }
          for (int t = t0; t < t0 + nt; t++) burst((V*)(vt + Y_AT[s]) + (size_t)(t * CT[s] * 4 + n) * 16, b + (t - t0) * 16, 16);
          const V all = add_sf(add_sf(sum[0], sum[1]), add_sf(sum[2], sum[3]));
          acc[part][n] = s < 2 ? all : root(all);
        }
      }
      static void grn(int s, int parts, int gamma_at) {
        const int n = CT[s] * 4;
        const V* gamma = (const V*)(wt + gamma_at);
        V all = Q6_V_vzero(), g[24];
        for (int c = 0; c < n; c++) {
          V x = acc[0][c];
          if (s < 2) {
            for (int i = 1; i < parts; i++) x = add_sf(x, acc[i][c]);
            g[c] = x = root(x);
          }
          all = Q6_Vqf32_vadd_Vqf32Vsf(all, x);
        }
        for (int i = 0; i < 5; i++) all = merge(all, all);
        float m[32] __attribute__((aligned(128)));
        *(V*)m = sf(all);
        grn_inv = 1.0f / (m[0] / (32 * n) + 1e-6f);
        if (s < 2) for (int c = 0; c < n; c++) factor[c] = factor_of(g[c], gamma[c]);
      }
      INL V scaled(V a, V b) { return Q6_Vhf_vmpy_VhfVhf(a, b); }
      static void scale_w(int s, int nn, int from, int to) {
        const int kt = CT[s] * 4;
        for (int n = 0; n < nn; n++)
          for (int k = 0; k < kt; k++) {
            /* tile vector i holds inputs 2i and 2i + 1: their two factors, halfwords 4i and 4i + 2 of factor[k] */
            const V f = Q6_V_lo_W(Q6_W_vdeal_VVR(factor[k], factor[k], -2));
            const V *a = (const V*)(vt + from) + (size_t)(n * kt + k) * 16; V* o = (V*)(vt + to) + (size_t)(n * kt + k) * 16;
            int w[32] __attribute__((aligned(128))); *(V*)w = f;
            for (int i = 0; i < 16; i++) o[i] = scaled(a[i], Q6_V_vsplat_R(w[i]));
          }
      }
      static void scale_y(int s, int n0, int nn, int gamma_at) {
        const int ct = CT[s] * 4;
        for (int n = n0; n < n0 + nn; n++) {
          const V f = factor_of(acc[0][n], ((const V*)(wt + gamma_at))[n]);
          for (int q = 0; q < NV[s]; q += 16) {
            V* y = tile_row(Y_AT[s], ct, n, q);
            for (int i = 0; i < 16 && q + i < NV[s]; i += 2) { const V a = scaled(y[i], f), b = scaled(y[i + 1], f); y[i] = a; y[i + 1] = b; }
          }
        }
      }
      /* phase 1 of a plane's row from phase 0 */
      INL void second_phase(int s, int c, int y) {
        const V* a = plane(s, c, y, 0); V* o = plane(s, c, y, 1);
        for (int x = -1; x < WP[s]; x++) o[x] = Q6_Vh_vshuffo_VhVh(Q6_Vw_vasl_VwR(a[x + 1], 16), a[x]);
      }
      static void clear_edges(int s, int y0, int y1) {
        const int n = WP[s] + 4;
        for (int c = 0; c < CT[s]; c++) {
          if (y0 == 0) memset(plane(s, c, -3, 0) - 2, 0, (size_t)3 * 2 * n * 128);
          if (y1 == H[s]) memset(plane(s, c, H[s], 0) - 2, 0, (size_t)3 * 2 * n * 128);
          for (int y = y0; y < y1; y++)
            for (int p = 0; p < 2; p++) { V* r = plane(s, c, y, p); r[-2] = r[-1] = r[WP[s]] = r[WP[s] + 1] = Q6_V_vzero(); }
        }
      }
      /* a matrix's outputs into the map, rows y0 .. y1 of the tile order. mode 0: added to it (a block's residual), 1: the stem (bias, LayerNorm),
       * 2: a downsampling */
      INL void plane_out(const int s, int y0, int y1, int c0, int c1, const int mode) {
        const int ct = CT[s], wp = WP[s];
        const V even = Q6_V_vsplat_R(0xFFFF);
        if (mode && s >= 2) clear_edges(s, y0, y1);
        if (mode && s < 2 && y0 == 0) clear_blocks(s);
        for (int r = y0; r < y1; r++) {
          const int y = row_of(s, r);
          if (mode == 1) {
            V t[3 * 28]; int mean[64], scale[64];
            const V *g = (const V*)(wt + STEM_GAIN), *o = (const V*)(wt + STEM_OFFSET);
            for (int c = 0; c < ct; c++) for (int x = 0; x < wp; x++) t[c * wp + x] = *tile_row(R_AT[s], ct, c, r * wp + x);
            row_stats(t, ct, wp, mean, scale);
            for (int c = 0; c < ct; c++)
              for (int x = 0; x < wp; x++)
                plane(s, c, y, 0)[x] = Q6_Vhf_equals_Vqf16(Q6_Vqf16_vadd_Vqf16Vhf(Q6_Vqf16_vmpy_VhfVhf(normed(t[c * wp + x], mean[x], scale[x]), g[c]), o[c]));
            for (int c = 0; c < ct; c++) {
              V l[2 + 28 + 10];
              for (int x = 0; x < wp + 12; x++) l[x] = x < 2 || x >= wp + 2 ? Q6_V_vzero() : plane(s, c, y, 0)[x - 2];
              spread(s, c, y, l + 2);
            }
          } else if (s < 2) {
            V l[2 + 28 + 10]; int at[32];
            for (int x = 0; x < 2; x++) l[x] = Q6_V_vzero();
            for (int x = wp + 2; x < wp + 12; x++) l[x] = Q6_V_vzero();
            row_offsets(at, ct, wp, r);
            for (int c = c0; c < c1; c++) {
              const V* from = (const V*)(vt + R_AT[s]) + c * 16; V* p = plane(s, c, y, 0);
              for (int x = 0; x < wp; x += 2) {
                V u = from[at[x]], v = from[at[x + 1]];
                if (mode == 0) { u = add_hf(u, p[x]); v = add_hf(v, p[x + 1]); }
                p[x] = u; p[x + 1] = v; l[2 + x] = u; l[3 + x] = v;
              }
              spread(s, c, y, l + 2);
            }
          } else {
            for (int c = c0; c < c1; c++) {
              V* p = plane(s, c, y, 0);
              for (int x = 0; x < wp; x++) {
                V v = *tile_row(R_AT[s], ct, c, r * wp + x);
                if (mode == 0) v = add_hf(v, p[x]);
                if (s == 3 && x == wp - 1) v = Q6_V_vand_VV(v, even);
                p[x] = v;
              }
              second_phase(s, c, y);
            }
          }
        }
      }
      /* LayerNorm of stage s's map, then each 2x2 patch as one row of the next matrix's input; rows of the smaller map */
      static void down(int s, int y0, int y1) {
        const int ct = CT[s], wp = WP[s], op = WP[s + 1];
        V t[12 * 14]; int mean[64], scale[64];
        for (int r = y0; r < y1; r++)
          for (int dy = 0; dy < 2; dy++) {
            const int y = row_of(s + 1, r);
            for (int c = 0; c < ct; c++) for (int x = 0; x < wp; x++) t[c * wp + x] = plane(s, c, 2 * y + dy, 0)[x];
            row_stats(t, ct, wp, mean, scale);
            for (int c = 0; c < ct; c++)
              for (int x = 0; x < op; x++) {
                const V a = normed(t[c * wp + 2 * x], mean[2 * x], scale[2 * x]);
                const V b = 2 * x + 1 < wp ? normed(t[c * wp + 2 * x + 1], mean[2 * x + 1], scale[2 * x + 1]) : Q6_V_vzero();
                *tile_row(A_AT[s + 1], 4 * ct, 2 * dy * ct + c, r * op + x) = Q6_Vh_vshuffe_VhVh(b, a);
                *tile_row(A_AT[s + 1], 4 * ct, (2 * dy + 1) * ct + c, r * op + x) = Q6_Vh_vshuffo_VhVh(b, a);
              }
          }
      }
      /* the image's 4x4 patches [colour][4][4] as rows of the first matrix's input */
      static void stem(int y0, int y1) {
        for (int r = y0; r < y1; r++) {
          const int y = row_of(0, r);
          for (int x = 0; x < 28; x++) for (int k = 0; k < 2; k++) *tile_row(A_AT[0], 2, k, r * 28 + x) = Q6_V_vzero();
          for (int k = 0; k < 12; k++) {
            const pixel_t* src = image + ((k / 4) * 224 + 4 * y + k % 4) * 224;
            uint64_t h[64] __attribute__((aligned(128)));
            __asm__ volatile("l2fetch(%0, %1)" ::"r"(src + 4 * 224), "r"((128u << 16) | (128u << 8) | (unsigned)(224 * sizeof *src / 128 + (PIXELS ? 1 : 0))));
            #if PIXELS
            for (int i = 0; i < 2; i++) {  /* 224 bytes: the second vector takes the last 128 */
              const W2 d = Q6_Wuh_vunpack_Vub(*(const UV*)(src + 96 * i));
              *(UV*)((uint16_t*)h + 96 * i) = Q6_Vhf_vcvt_Vuh(Q6_V_lo_W(d)); *(UV*)((uint16_t*)h + 96 * i + 64) = Q6_Vhf_vcvt_Vuh(Q6_V_hi_W(d));
            }
            #else
            for (int i = 0; i < 4; i++) {
              W2 d = Q6_W_vdeal_VVR(i < 3 ? *(const UV*)(src + 64 * i + 32) : Q6_V_vzero(), *(const UV*)(src + 64 * i), -4);
              ((V*)h)[i] = hf_of(Q6_V_lo_W(d), Q6_V_hi_W(d));
            }
            #endif
            for (int x = 0; x < 28; x++) {
              const uint64_t a = h[2 * x], b = h[2 * x + 1], e = Q6_P_shuffeh_PP(b, a), o = Q6_P_shuffoh_PP(b, a);
              uint64_t* t = (uint64_t*)tile_row(A_AT[0], 2, k / 8, r * 28 + x) + 2 * (k % 8);
              t[0] = Q6_P_combine_RR((unsigned)o, (unsigned)e);
              t[1] = Q6_P_combine_RR((unsigned)(o >> 32), (unsigned)(e >> 32));
            }
          }
        }
      }
      static void head(void) {
        V t[24]; int mean[64], scale[64];
        const V one = Q6_Vh_vsplat_R(0x3C00), inv = splat(1.0f / 49), z = Q6_V_vzero();
        for (int c = 0; c < 24; c++) {
          V a = z;
          for (int y = 0; y < 7; y++) for (int x = 0; x < 4; x++) {
            const W2 v = Q6_Wqf32_vmpy_VhfVhf(plane(3, c, y, 0)[x], one);
            a = Q6_Vqf32_vadd_Vqf32Vqf32(a, Q6_Vqf32_vadd_Vqf32Vqf32(Q6_V_lo_W(v), Q6_V_hi_W(v)));
          }
          a = mul_sf(sf(a), inv);
          t[c] = hf_of(a, a);
        }
        row_stats(t, 24, 1, mean, scale);
        for (int c = 0; c < 24; c++) *tile_row(A_AT[3], 24, c, 0) = normed(t[c], mean[0], scale[0]);
      }
      static void head_out(void) {
        const V one = Q6_Vh_vsplat_R(0x3C00);
        for (int n = 0; n < 32; n++)
          ((UV*)result)[n] = sf(Q6_V_lo_W(Q6_Wqf32_vmpy_VhfVhf(*tile_row(R_AT[3], 32, n, 0), one)));
      }
      static void dump_plane(int s) {  /* (tests) [row][pair][channel block] of the plane */
        for (int y = 0; y < H[s]; y++) for (int x = 0; x < WP[s]; x++) for (int c = 0; c < CT[s]; c++)
          ((UV*)result)[(y * WP[s] + x) * CT[s] + c] = plane(s, c, y, 0)[x];
      }
      static void run_task(const task_t* t);
      INL void rest(void) { __asm__ volatile("pause(#8)"); }  /* leaves the issue slots to the threads that work */

      INL int load_done(int i) { return queued > i && (((volatile desc_t*)&D[last_desc[i]])->ctl & (1u << 31)); }
      INL void run_at(int i) {
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (TRACE) trace_t[i][0] = ticks();
        run_task(TASK + i);
        __asm__ volatile("barrier" ::: "memory");
        if (TRACE) trace_t[i][1] = ticks();
        done[i] = 1;
      }
      static void helper(unsigned char** R, int slice) {
        (void)R; (void)slice;
        for (int i; (i = __atomic_fetch_add(&next_task, 1, __ATOMIC_RELAXED)) < NTASK;) {
          const task_t* t = TASK + i;
          for (int k = t->lo; k < t->hi; k++) while (!done[k]) rest();
          while (jobs_done < t->jobs) rest();
          if (t->loads) while (!load_done(t->loads - 1)) rest();
          run_at(i);
        }
      }
      /* the matrix thread, while it waits: the next task, if nothing holds it up (it must not wait for its own jobs) */
      static int help(void) {
        int i = __atomic_load_n(&next_task, __ATOMIC_RELAXED);
        if (i >= NTASK) return 0;
        const task_t* t = TASK + i;
        if (jobs_done < t->jobs || (t->loads && !load_done(t->loads - 1))) return 0;
        for (int k = t->lo; k < t->hi; k++) if (!done[k]) return 0;
        if (!__atomic_compare_exchange_n(&next_task, &i, i + 1, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return 0;
        run_at(i);
        return 1;
      }
      /* the loads whose destination is free, in order. (dmpoll while anything waits for the engine: a copy can wait on a VTCM
       * translation miss until the thread that queued it executes a DMA instruction) */
      INL void queue_loads(int jobs) {
        static desc_t* tail; static int d;
        if (jobs < 0) { tail = 0; d = 0; return; }
        while (queued < NLOAD && LOAD[queued].jobs <= jobs) {
          const load_t* l = LOAD + queued;
          for (int at = 0; at < l->bytes; at += PIECE, d++) {
            const int n = l->bytes - at < PIECE ? l->bytes - at : PIECE;
            D[d].next = 0; D[d].ctl = (unsigned)n | (1u << 30); D[d].src = wt + l->src + at; D[d].dst = vt + l->dst + at;
            __asm__ volatile("barrier" ::: "memory");
            if (tail) __asm__ volatile("release(%0):at\n\tdmlink(%1, %0)" : : "r"(D + d), "r"(tail) : "memory");
            else __asm__ volatile("release(%0):at\n\tdmstart(%0)" : : "r"(D + d) : "memory");
            tail = D + d;
          }
          last_desc[queued] = d - 1;
          __asm__ volatile("barrier" ::: "memory");
          queued++;
        }
      }
      INL void poll(void) { unsigned st; __asm__ volatile("%0 = dmpoll" : "=r"(st) : : "memory"); (void)st; rest(); }
      /* the accumulators += a row of n activation tiles * a column of weight tiles, up to 32 tiles a read. A read that crosses a
       * page of VTCM's mapping kills the process (V68): PAGE divides them all */
      INL void multiply(const unsigned char* a, const unsigned char* w, int n) {
        for (int k = 0, m; k < n; k += m) {
          const int pw = (int)((PAGE - ((uintptr_t)(w + k * 2048) & (PAGE - 1))) >> 11);
          const int pa = (int)((PAGE - ((uintptr_t)(a + k * 2048) & (PAGE - 1))) >> 11);
          m = n - k < 32 ? n - k : 32;
          if (m > pw) m = pw;
          if (m > pa) m = pa;
          const int l = m * 2048 - 1;
          __asm__ volatile("{ activation.hf = mxmem(%0,%1):deep\n weight.hf = mxmem(%2,%3) }" ::"r"(a + k * 2048), "r"(l), "r"(w + k * 2048), "r"(l) : "memory");
        }
      }
      INL void store_tile(unsigned char* o) { __asm__ volatile("mxmem(%0,%1):after.hf = acc" ::"r"(o), "r"(0) : "memory"); }
      static void matrix(unsigned char** R) {
        (void)R;
        int tables = -1;
        queue_loads(-1);
        for (int i = 0; i < NJOB; i++) {
          const job_t* j = JOB + i;
          queue_loads(i);
          for (int k = j->lo; k < j->hi; k++) while (!done[k]) if (!help()) poll();
          if (j->loads) while (!load_done(j->loads - 1)) if (!help()) poll();
          if (TRACE) trace_j[i][0] = ticks();
          if (j->bias != tables) { memcpy(vt + BIAS_AT, wt + j->bias, (size_t)(j->kt ? j->nn : j->stride) * 256); tables = j->bias; }  /* (the job before has ended) */
          __asm__ volatile("barrier" ::: "memory");
          if (!j->kt) {
            const int s = j->nn, y = j->nt;
            for (int g = 0; g < j->stride; g++) {
              __asm__ volatile("bias = mxmem(%0)" ::"r"(vt + BIAS_AT + g * 256) : "memory");
              for (int b = 0; b < anchors(s); b++) {
                for (int d = 0; d < 7; d++) multiply((unsigned char*)block_tile(s, g, y + d - 3, b - 1), vt + j->w + (g * 21 + d * 3) * 2048, 3);
                store_tile(vt + j->o + (b * j->stride + g) * 2048);
              }
            }
          } else for (int t = 0; t < j->nt; t++) for (int n = 0; n < j->nn; n++) {
            __asm__ volatile("bias = mxmem(%0)" ::"r"(vt + BIAS_AT + n * 256) : "memory");
            const unsigned char *a = vt + j->a + t * j->kt * 2048, *w = vt + j->w + n * j->kt * 2048;
            multiply(a, w, j->kt);
            store_tile(vt + j->o + (t * j->stride + n) * 2048);
          }
          __asm__ volatile("barrier" ::: "memory");
          if (TRACE) trace_j[i][1] = ticks();
          jobs_done = i + 1;
        }
        { unsigned st; __asm__ volatile("%0 = dmwait" : "=r"(st) : : "memory"); (void)st; }
      }
    C

    # the program: input [3, 224, 224] fp32, normalized, or (pixels) uint8; output 1024 fp32 (the logits, then padding), or with `stop` a feature map, and with
    # `trace` the ticks (19.2 MHz) at which each task and job started and ended
    def self.capture(meta, blob, stop: nil, trace: false, pixels: false)
      at = meta.fetch("at")
      plan = Plan.new(meta.fetch("depths"), meta.fetch("repeats"), at, stop: stop, pixels: pixels)
      nout = stop ? 56 * 28 * 3 * 128 : 4096
      ntr = trace ? ((plan.tasks.size + plan.jobs.size) * 8 + 127) / 128 * 128 : 0
      name = "looped_convnext"
      ptr = "restrict __attribute__((align_value(128)))"
      src = source(plan, at.fetch("stem.gain"), at.fetch("stem.offset"), trace: trace, pixels: pixels)
      src += <<~C
        __attribute__((noinline)) void #{name}(float* #{ptr} data0, pixel_t* #{ptr} data1, unsigned char* #{ptr} data2) {
          vt = __hmx_vtcm; wt = data2; image = data1; result = data0;
          memset((void*)done, 0, sizeof done);
          jobs_done = next_task = queued = 0;
          __asm__ volatile("barrier" ::: "memory");
          const int n = g_pool_size() > 1 ? g_pool_size() - 1 : 1;
          g_pool_run(helper, 0, n, matrix, 0);
          if (TRACE) { memcpy((char*)data0 + #{nout}, trace_t, sizeof trace_t); memcpy((char*)data0 + #{nout} + sizeof trace_t, trace_j, sizeof trace_j); }
        }
      C
      ni = 3 * 224 * 224 * (pixels ? 1 : 4)
      regions = { 0 => DSPGraph::Region.new(nout + ntr, nil), 1 => DSPGraph::Region.new(ni, nil), 2 => DSPGraph::Region.new(blob.bytesize, blob) }
      call = DSPGraph::Call.new(name, src + DSPGraph::BOILER_SPLIT, [[0, 0, nout + ntr], [1, 0, ni], [2, 0, blob.bytesize]], [0], 0)
      env = { "DSP_GRAPH_REUSE" => "1", "DSP_GRAPH_VTCM_KB" => "0", "HMX_VTCM_KB" => VTCM_KB.to_s }
      cap = DSPGraph::Capture.new(regions, [call], [1], [0, 0, nout + ntr], [], env, [0], "v68")
      lines = ["ncalls 1", "threads 4", "output_bytes #{nout + ntr}", "input 0 #{pixels ? 2 : 1} #{ni} 0", "name 0 #{name}",
               "output 1 #{(nout + ntr) / 4} #{(nout + ntr) / 4}"]
      [cap, lines, plan]
    end
  end
end
