# frozen_string_literal: true

# AMD XDNA2 (AIE2P / Strix Halo) Layer-Sequential Engine Descriptor, Arena Layout,
# Chunk Planner, Weight Packer, and Reference Evaluator.
#
# Ported from onnx-simplifier `scripts/xdna/layer_engine.py` into pure Ruby
# (CRuby 3.x stdlib only, zero external dependencies).
#
# Every conv/op layer is one Job spread over 32 AIE2P cores (8 columns x 4 rows).
# Activations live in a DDR arena of fixed-size slots (SLOT_BYTES = 32 * 512 = 16 KB):
# output channel block `g` (8 channels) is produced by core `g / nbc` and stored at
# `core * region_bytes + local * pixels * 8`.

module UopGen
  module XdnaLayerEngine
    REGION_BYTES      = 512
    CORES             = 32
    COLS              = 8
    ROWS              = 4
    SLOT_BYTES        = CORES * REGION_BYTES
    ENGINE_SLOT_BYTES = 4096
    DESC_BYTES        = 192
    DESC_WORDS        = DESC_BYTES / 4
    TILE              = 8
    STEM_JOBS         = 5
    STEM_SLOTS        = 9

    # Descriptor word indices (must stay in sync with kernels/layer_engine.cc).
    D_NBP      = 0
    D_NCP      = 1
    D_W        = 2
    D_H        = 3
    D_OW       = 4
    D_OH       = 5
    D_S        = 6
    D_MODE     = 7
    D_NTAPS    = 8
    D_TAP0     = 9
    D_NB       = 18 # D_TAP0 + 9
    D_TT0      = 19
    D_TTN      = 20
    D_FIRST    = 21
    D_LAST     = 22
    D_SHIFT    = 23
    D_RELU     = 24
    D_IN_FLIP  = 25
    D_OUT_FLIP = 26
    D_RES      = 27
    D_EA       = 28
    D_EB       = 29
    D_BIAS     = 30
    D_CORE     = 31
    D_TI0      = 32
    D_CP0      = 33
    D_REG      = 34
    D_CLAMP    = 35
    D_KSZ      = 36

    MODE_CONV_DIRECT = 0
    MODE_CONV_GATHER = 1
    MODE_DW          = 4
    MODE_LUT         = 5
    MODE_COPY        = 6
    MODE_UP          = 7
    MODE_MAXPOOL     = 8
    MODE_ADD         = 9
    MODE_GAP         = 10
    MODE_BMUL        = 11
    MODE_AVGPOOL     = 12
    MODE_D2S         = 13
    MODE_CGATHER     = 14
    MODE_AMM         = 15

    SINGLE_CHUNK_KINDS = %w[
      pool dw lut copy up maxpool add gap bmul avgpool d2s amm cgather
    ].freeze

    SPECIAL_PACK_KINDS = %w[
      dw lut copy up maxpool add gap bmul avgpool d2s amm cgather
    ].freeze

    # Where a tensor's channel blocks live inside an arena slot.
    Layout = Struct.new(:nb, :nbc, :w, :h, :region_bytes, keyword_init: false) do
      def initialize(nb, nbc, w, h, region_bytes = REGION_BYTES)
        super(nb, nbc, w, h, region_bytes)
      end

      def ncp
        (nb + nbc - 1) / nbc
      end

      def pixels
        w * h
      end

      def channels
        nb * TILE
      end
    end

    module_function

    def layout_for(channels, w, h)
      nb = channels / TILE
      nbc = (nb + CORES - 1) / CORES
      Layout.new(nb, nbc, w, h, REGION_BYTES)
    end

    # Convert dense [pixel][channel] byte array (flat Array of uint8 or binary String)
    # into a SLOT_BYTES binary String laid out by producing core region.
    def to_arena(dense, layout)
      bytes = dense.is_a?(String) ? dense.bytes : dense
      slot = Array.new(SLOT_BYTES, 0)
      p_cnt = layout.pixels
      ch = layout.nb * TILE
      layout.nb.times do |g|
        core, local = g.divmod(layout.nbc)
        base = core * layout.region_bytes + local * p_cnt * TILE
        p_cnt.times do |px|
          src = px * ch + g * TILE
          dst = base + px * TILE
          TILE.times { |t| slot[dst + t] = bytes[src + t] & 0xFF }
        end
      end
      slot.pack("C*")
    end

    # Inverse of to_arena: returns binary String of length pixels * channels.
    def from_arena(slot_bytes, layout)
      slot = slot_bytes.is_a?(String) ? slot_bytes.bytes : slot_bytes
      p_cnt = layout.pixels
      ch = layout.nb * TILE
      out = Array.new(p_cnt * ch, 0)
      layout.nb.times do |g|
        core, local = g.divmod(layout.nbc)
        base = core * layout.region_bytes + local * p_cnt * TILE
        p_cnt.times do |px|
          src = base + px * TILE
          dst = px * ch + g * TILE
          TILE.times { |t| out[dst + t] = slot[src + t] & 0xFF }
        end
      end
      out.pack("C*")
    end

    def valid_taps(h, w, oh, ow, stride)
      taps = []
      9.times do |tap|
        ky, kx = tap.divmod(3)
        hit = false
        oh.times do |y|
          iy = y * stride + ky - 1
          next if iy < 0 || iy >= h

          ow.times do |x|
            ix = x * stride + kx - 1
            if ix >= 0 && ix < w
              hit = true
              break
            end
          end
          break if hit
        end
        taps << tap if hit
      end
      taps
    end

    # Round-half-to-even symmetric shift (matches AIE2P srs / numpy rint(|v| / 2^s) * sign(v)).
    def rse(val, shift)
      return val if shift == 0 && val.is_a?(Integer)

      scale = (1 << shift).to_f
      mag = val.abs / scale
      floor_m = mag.floor
      frac = mag - floor_m
      rounded =
        if frac > 0.5
          floor_m + 1
        elsif frac < 0.5
          floor_m
        else
          floor_m.even? ? floor_m : floor_m + 1
        end
      val < 0 ? -rounded : rounded
    end

    def clamp_i8(v)
      return -128 if v < -128
      return 127 if v > 127

      v
    end

    def u8_to_i8(b)
      b &= 0xFF
      b >= 128 ? b - 256 : b
    end

    # Weight tensor helper: stores [oc, ic, kh, kw] int8 values in row-major flat array.
    class WeightTensor
      attr_reader :oc, :ic, :kh, :kw, :data

      def initialize(oc, ic, kh, kw, data = nil)
        @oc = oc
        @ic = ic
        @kh = kh
        @kw = kw
        expected = oc * ic * kh * kw
        if data.nil?
          @data = Array.new(expected, 0)
        else
          raise ArgumentError, "weight length #{data.length} != #{expected}" if data.length != expected

          @data = data.map(&:to_i)
        end
      end

      def shape
        [@oc, @ic, @kh, @kw]
      end

      def [](o, i, ky, kx)
        @data[((o * @ic + i) * @kh + ky) * @kw + kx]
      end

      def pad_oc(extra)
        return self if extra <= 0

        pad_len = extra * @ic * @kh * @kw
        WeightTensor.new(@oc + extra, @ic, @kh, @kw, @data + Array.new(pad_len, 0))
      end
    end

    class Job
      attr_accessor :name, :weight, :bias, :in_slot, :out_slot, :in_layout,
                    :stride, :shift, :relu, :in_flip, :out_flip,
                    :res_slot, :res_mode, :ea, :eb, :kind,
                    :copy_spec, :b_layout, :pad, :factor,
                    :chan_spec, :heads, :amm_t, :ceil_pool, :exp,
                    :clamp, :table, :stem_chunk, :out_span_slots
      attr_reader :out_layout, :taps

      def initialize(
        name:,
        weight:,
        bias:,
        in_slot:,
        out_slot:,
        in_layout:,
        stride: 1,
        shift: 8,
        relu: true,
        in_flip: false,
        out_flip: false,
        res_slot: nil,
        res_mode: 0,
        ea: 0,
        eb: 0,
        kind: "conv",
        copy_spec: nil,
        b_layout: nil,
        pad: nil,
        factor: 1,
        chan_spec: nil,
        heads: 1,
        amm_t: false,
        ceil_pool: false,
        exp: 0,
        clamp: 127,
        table: nil,
        stem_chunk: nil,
        out_span_slots: 1
      )
        @name = name
        @weight = weight
        @bias = bias.map(&:to_i)
        @in_slot = in_slot
        @out_slot = out_slot
        @in_layout = in_layout
        @stride = stride
        @shift = shift
        @relu = relu
        @in_flip = in_flip
        @out_flip = out_flip
        @res_slot = res_slot
        @res_mode = res_mode
        @ea = ea
        @eb = eb
        @kind = kind
        @copy_spec = copy_spec
        @b_layout = b_layout
        @pad = pad
        @factor = factor
        @chan_spec = chan_spec
        @heads = heads
        @amm_t = amm_t
        @ceil_pool = ceil_pool
        @exp = exp
        @clamp = clamp
        @table = table
        @stem_chunk = stem_chunk
        @out_span_slots = out_span_slots

        if %w[conv dw].include?(@kind) && (@weight.oc % TILE != 0)
          extra = (-@weight.oc) % TILE
          @weight = @weight.pad_oc(extra)
          @bias = @bias + Array.new(extra, 0)
        end

        oc = @weight.oc
        kh = @weight.kh
        s = @stride
        p_val = @pad.nil? ? (kh / 2) : @pad
        ow = (@in_layout.w + 2 * p_val - kh) / s + 1
        oh = (@in_layout.h + 2 * p_val - kh) / s + 1

        case @kind
        when "pool"
          ow = @in_layout.w / 2
          oh = @in_layout.h / 2
        when "lut", "copy", "add", "bmul", "amm", "cgather"
          ow = @in_layout.w
          oh = @in_layout.h
        when "gap"
          ow = 1
          oh = 1
        when "avgpool"
          ow = (@in_layout.w - @factor) / s + 1
          oh = (@in_layout.h - @factor) / s + 1
        when "d2s", "up"
          ow = @in_layout.w * @factor
          oh = @in_layout.h * @factor
        when "maxpool"
          mp = @pad.nil? ? ((@factor - 1) / 2) : @pad
          pooled = lambda do |n|
            o = (n + 2 * mp - @factor + (@ceil_pool ? (s - 1) : 0)) / s + 1
            (@ceil_pool && (o - 1) * s >= n + mp) ? (o - 1) : o
          end
          ow = pooled.call(@in_layout.w)
          oh = pooled.call(@in_layout.h)
        end

        @out_layout = XdnaLayerEngine.layout_for(oc, ow, oh)

        if %w[dw lut up maxpool add].include?(@kind) && @out_layout.nbc != @in_layout.nbc
          raise ArgumentError, "#{@name}: depthwise/table jobs need the same channel blocking in and out"
        end

        if %w[lut copy up maxpool add gap bmul avgpool d2s amm cgather].include?(@kind)
          @taps = [0]
        elsif kh == 3
          @taps = XdnaLayerEngine.valid_taps(@in_layout.h, @in_layout.w, oh, ow, s)
        else
          @taps = s > 1 ? [4] : [0]
        end
      end

      def gather?
        return false if @weight.kh == 3 && @stride == 1 && @taps == [4]

        @weight.kh == 3 || @stride > 1
      end

      def blocks_for_core(core)
        lo = core * @out_layout.nbc
        return [] if lo >= @out_layout.nb

        hi = [lo + @out_layout.nbc, @out_layout.nb].min
        (lo...hi).to_a
      end
    end

    def plan_chunks(job, payload)
      nbp = job.in_layout.nbc
      step_bytes = job.out_layout.nbc * nbp * 64
      bias = job.out_layout.nbc * TILE * 4
      per_chunk = (payload - bias) / step_bytes
      if per_chunk < 1
        raise ArgumentError,
              "#{job.name}: one reduction step (#{step_bytes} B + bias) does not fit a #{payload} B slot"
      end
      per_chunk
    end

    def n_chunks(job, payload)
      return 1 if SINGLE_CHUNK_KINDS.include?(job.kind)

      steps = job.taps.length * job.in_layout.ncp
      per = plan_chunks(job, payload)
      (steps + per - 1) / per
    end

    def pack_desc(words)
      raise ArgumentError, "descriptor must have #{DESC_WORDS} words" unless words.length == DESC_WORDS

      words.pack("l<*")
    end

    def unpack_desc(bytes)
      bytes[0, DESC_BYTES].unpack("l<*")
    end

    # Pack a Job into weight-stream objects: Array[COLS][n_chunks][ROWS] of binary Strings of length slot_bytes.
    def pack_job(job, slot_bytes = ENGINE_SLOT_BYTES)
      payload = slot_bytes - DESC_BYTES
      lay_in = job.in_layout
      lay_out = job.out_layout

      if SPECIAL_PACK_KINDS.include?(job.kind)
        out = Array.new(COLS) { [Array.new(ROWS) { +"\0" * slot_bytes }] }
        CORES.times do |core|
          col, row = core.divmod(ROWS)
          blocks = job.blocks_for_core(core)
          desc = Array.new(DESC_WORDS, 0)
          desc[D_W] = lay_in.w
          desc[D_H] = lay_in.h
          desc[D_OW] = lay_out.w
          desc[D_OH] = lay_out.h
          desc[D_S] = job.stride
          desc[D_NB] = blocks.length
          desc[D_CORE] = core
          desc[D_FIRST] = 1
          desc[D_LAST] = 1
          desc[D_SHIFT] = job.shift
          desc[D_RELU] = job.relu ? 1 : 0
          desc[D_IN_FLIP] = job.in_flip ? 1 : 0
          desc[D_OUT_FLIP] = job.out_flip ? 1 : 0
          desc[D_CLAMP] = job.clamp
          desc[D_REG] = lay_in.region_bytes
          slot = out[col][0][row]

          case job.kind
          when "avgpool"
            desc[D_MODE] = MODE_AVGPOOL
            desc[D_NTAPS] = job.factor
            desc[D_S] = job.stride
            slot[0, DESC_BYTES] = pack_desc(desc)
          when "d2s"
            f = job.factor
            desc[D_MODE] = MODE_D2S
            desc[D_S] = f
            slot[0, DESC_BYTES] = pack_desc(desc)
            unless blocks.empty?
              tab = []
              blocks.each do |g|
                (f * f).times do |tap|
                  cp, local = (tap * lay_out.nb + g).divmod(lay_in.nbc)
                  tab << (cp * lay_in.region_bytes + local * lay_in.pixels * TILE)
                end
              end
              packed = tab.pack("l<*")
              slot[DESC_BYTES, packed.bytesize] = packed
            end
          when "amm"
            a_ch = lay_in.nb * 8
            oc_total = lay_out.nb * 8
            kb = a_ch / job.heads / 8
            obh = oc_total / job.heads / 8
            desc[D_MODE] = MODE_AMM
            desc[D_NTAPS] = kb
            desc[D_S] = obh
            desc[D_NBP] = lay_in.nbc
            desc[D_NCP] = job.b_layout.nbc
            desc[D_TT0] = job.b_layout.region_bytes
            desc[D_EA] = job.amm_t ? kb : obh
            desc[D_EB] = job.amm_t ? 1 : 0
            desc[D_TTN] = lay_out.nbc
            slot[0, DESC_BYTES] = pack_desc(desc)
          when "cgather"
            desc[D_MODE] = MODE_CGATHER
            slot[0, DESC_BYTES] = pack_desc(desc)
            unless blocks.empty?
              tab = []
              blocks.each do |g|
                8.times do |c|
                  which, ch = job.chan_spec[g * 8 + c]
                  if ch < 0
                    tab << -1
                  else
                    src_layout = which != 0 ? job.b_layout : lay_in
                    cp, local = (ch / 8).divmod(src_layout.nbc)
                    tab << ((which << 24) | (cp * src_layout.region_bytes + local * src_layout.pixels * TILE + (ch % 8)))
                  end
                end
              end
              packed = tab.pack("l<*")
              slot[DESC_BYTES, packed.bytesize] = packed
            end
          when "gap", "bmul"
            desc[D_MODE] = job.kind == "gap" ? MODE_GAP : MODE_BMUL
            if job.kind == "bmul"
              desc[D_TT0] = job.b_layout.region_bytes
              desc[D_EB] = (job.b_layout.pixels == lay_in.pixels && lay_in.pixels > 1) ? 1 : 0
            end
            slot[0, DESC_BYTES] = pack_desc(desc)
          when "add"
            desc[D_MODE] = MODE_ADD
            desc[D_EA] = job.ea
            desc[D_EB] = job.eb
            desc[D_TT0] = job.b_layout.region_bytes
            slot[0, DESC_BYTES] = pack_desc(desc)
          when "copy", "up", "maxpool"
            desc[D_MODE] = { "copy" => MODE_COPY, "up" => MODE_UP, "maxpool" => MODE_MAXPOOL }[job.kind]
            desc[D_S] = job.factor if job.kind == "up"
            if job.kind == "maxpool"
              desc[D_NTAPS] = job.factor
              desc[D_S] = job.stride
              desc[D_KSZ] = job.pad.nil? ? ((job.factor - 1) / 2) : job.pad
            end
            desc[D_EA] = job.exp
            slot[0, DESC_BYTES] = pack_desc(desc)
            if job.kind == "copy" && !blocks.empty?
              tab = []
              blocks.each do |g|
                which, src_block, exp = job.copy_spec[g]
                src_layout = which != 0 ? job.b_layout : lay_in
                cp, local = src_block.divmod(src_layout.nbc)
                tab << which << (cp * src_layout.region_bytes + local * src_layout.pixels * TILE) << exp
              end
              packed = tab.pack("l<*")
              slot[DESC_BYTES, packed.bytesize] = packed
            end
          when "lut"
            desc[D_MODE] = MODE_LUT
            slot[0, DESC_BYTES] = pack_desc(desc)
            tbl = job.table.map { |b| b & 0xFF }.pack("C*")
            slot[DESC_BYTES, tbl.bytesize] = tbl
          when "dw"
            ksz = job.weight.kh
            desc[D_MODE] = MODE_DW
            desc[D_NTAPS] = ksz * ksz
            desc[D_KSZ] = ksz
            nb = blocks.length
            tiles = nb * ksz * ksz * 64
            desc[D_BIAS] = (tiles + 3) & ~3
            if (desc[D_BIAS] + nb * TILE * 4) > payload
              raise ArgumentError, "#{job.name}: depthwise weights of #{nb} blocks do not fit a #{slot_bytes} B slot"
            end

            slot[0, DESC_BYTES] = pack_desc(desc)
            unless blocks.empty?
              body_bytes = []
              blocks.each do |g|
                (ksz * ksz).times do |ti|
                  ky, kx = ti.divmod(ksz)
                  # Tile 8 channels repeated across 8 rows (lane = row * 8 + channel)
                  8.times do
                    TILE.times do |c|
                      body_bytes << (job.weight[g * TILE + c, 0, ky, kx] & 0xFF)
                    end
                  end
                end
              end
              body_bytes << 0 while body_bytes.length < desc[D_BIAS]
              bias_slice = job.bias[(blocks.first * TILE)...((blocks.last + 1) * TILE)]
              packed = body_bytes.pack("C*") + bias_slice.pack("l<*")
              slot[DESC_BYTES, packed.bytesize] = packed
            end
          end
        end
        return out
      end

      if job.kind == "pool"
        out = Array.new(COLS) { [Array.new(ROWS) { +"\0" * slot_bytes }] }
        CORES.times do |core|
          col, row = core.divmod(ROWS)
          desc = Array.new(DESC_WORDS, 0)
          desc[D_W] = lay_in.w
          desc[D_H] = lay_in.h
          desc[D_OW] = lay_out.w
          desc[D_OH] = lay_out.h
          desc[D_MODE] = MODE_MAXPOOL
          desc[D_NTAPS] = 3
          desc[D_S] = 2
          desc[D_KSZ] = 1
          desc[D_NB] = core < lay_out.nb ? 1 : 0
          desc[D_CORE] = core
          desc[D_REG] = lay_in.region_bytes
          out[col][0][row][0, DESC_BYTES] = pack_desc(desc)
        end
        return out
      end

      # Standard 1x1 / 3x3 Conv job
      nbp = lay_in.nbc
      ncp = lay_in.ncp
      ntaps = job.taps.length
      steps = ntaps * ncp
      per = plan_chunks(job, payload)
      nch = (steps + per - 1) / per
      kh = job.weight.kh
      ic_total = job.weight.ic

      out = Array.new(COLS) { Array.new(nch) { Array.new(ROWS) { +"\0" * slot_bytes } } }
      CORES.times do |core|
        col, row = core.divmod(ROWS)
        blocks = job.blocks_for_core(core)
        nb = blocks.length
        nch.times do |chunk|
          tt0 = chunk * per
          ttn = [per, steps - tt0].min
          desc = Array.new(DESC_WORDS, 0)
          desc[D_NBP] = nbp
          desc[D_NCP] = ncp
          desc[D_W] = lay_in.w
          desc[D_H] = lay_in.h
          desc[D_OW] = lay_out.w
          desc[D_OH] = lay_out.h
          desc[D_S] = job.stride
          desc[D_MODE] = job.gather? ? MODE_CONV_GATHER : MODE_CONV_DIRECT
          desc[D_REG] = lay_in.region_bytes
          desc[D_NTAPS] = ntaps
          job.taps.each_with_index { |t, idx| desc[D_TAP0 + idx] = t }
          desc[D_NB] = nb
          desc[D_TT0] = tt0
          desc[D_TTN] = ttn
          desc[D_FIRST] = chunk == 0 ? 1 : 0
          desc[D_LAST] = chunk == nch - 1 ? 1 : 0
          desc[D_SHIFT] = job.shift
          desc[D_RELU] = job.relu ? 1 : 0
          desc[D_IN_FLIP] = job.in_flip ? 1 : 0
          desc[D_OUT_FLIP] = job.out_flip ? 1 : 0
          desc[D_RES] = job.res_mode
          desc[D_EA] = job.ea
          desc[D_EB] = job.eb
          tiles = nb * ttn * nbp * 64
          desc[D_BIAS] = (tiles + 3) & ~3
          desc[D_CORE] = core
          desc[D_TI0], desc[D_CP0] = tt0.divmod(ncp)
          desc[D_CLAMP] = job.clamp

          slot = out[col][chunk][row]
          slot[0, DESC_BYTES] = pack_desc(desc)
          next if nb == 0

          tile_bytes = []
          blocks.each do |g|
            ttn.times do |i|
              tt = tt0 + i
              ti, cp = tt.divmod(ncp)
              ky, kx = kh == 3 ? job.taps[ti].divmod(3) : [0, 0]
              nbp.times do |l|
                icb = cp * nbp + l
                # B[k][n] = W[oc = g*8 + n][ic = icb*8 + k][ky][kx]
                TILE.times do |k|
                  ic_idx = icb * TILE + k
                  TILE.times do |n|
                    val = ic_idx < ic_total ? job.weight[g * TILE + n, ic_idx, ky, kx] : 0
                    tile_bytes << (val & 0xFF)
                  end
                end
              end
            end
          end
          tile_bytes << 0 while tile_bytes.length < desc[D_BIAS]
          bias_slice = job.bias[(blocks.first * TILE)...((blocks.last + 1) * TILE)]
          packed = tile_bytes.pack("C*") + bias_slice.pack("l<*")
          slot[DESC_BYTES, packed.bytesize] = packed
        end
      end
      out
    end

    # Pure-Ruby reference evaluator for dense [pixel][channel] uint8 byte strings.
    def reference(job, act_bytes, resid_bytes = nil)
      act = act_bytes.is_a?(String) ? act_bytes.bytes : act_bytes
      resid = resid_bytes.nil? ? nil : (resid_bytes.is_a?(String) ? resid_bytes.bytes : resid_bytes)
      lay = job.in_layout
      oh = job.out_layout.h
      ow = job.out_layout.w
      in_ch = lay.channels
      out_ch = job.out_layout.channels

      rescale_u8 = lambda do |b, exp|
        return b & 0xFF if exp == 0

        v = (b & 0xFF) - 128
        scaled = exp > 0 ? (v << exp) : rse(v, -exp)
        clamp_i8(scaled) + 128
      end

      case job.kind
      when "lut"
        return act.map { |b| job.table[b & 0xFF] & 0xFF }.pack("C*")
      when "add"
        c = job.ea < job.eb ? [-job.ea, 0].max : [-job.eb, 0].max
        out = Array.new(act.length, 0)
        act.length.times do |i|
          total = (((act[i] & 0xFF) - 128) << (job.ea + c)) + (((resid[i] & 0xFF) - 128) << (job.eb + c))
          out[i] = clamp_i8(rse(total, c)) + 128
        end
        return out.pack("C*")
      when "copy"
        p_cnt = lay.pixels
        out = Array.new(p_cnt * job.copy_spec.length * TILE, 0)
        p_cnt.times do |px|
          job.copy_spec.each_with_index do |(which, block, exp), dst_blk|
            src = which != 0 ? resid : act
            src_ch = (which != 0 ? job.b_layout : lay).channels
            TILE.times do |t|
              v = src[px * src_ch + block * TILE + t]
              out[px * out_ch + dst_blk * TILE + t] = rescale_u8.call(v, exp)
            end
          end
        end
        return out.pack("C*")
      when "up"
        f = job.factor
        out = Array.new(oh * ow * in_ch, 0)
        lay.h.times do |y|
          lay.w.times do |x|
            src_off = (y * lay.w + x) * in_ch
            f.times do |dy|
              f.times do |dx|
                dst_off = ((y * f + dy) * ow + (x * f + dx)) * in_ch
                in_ch.times { |c| out[dst_off + c] = rescale_u8.call(act[src_off + c], job.exp) }
              end
            end
          end
        end
        return out.pack("C*")
      when "maxpool", "pool"
        k = job.kind == "pool" ? 3 : job.factor
        s = job.kind == "pool" ? 2 : job.stride
        pad = job.kind == "pool" ? 1 : (job.pad.nil? ? ((k - 1) / 2) : job.pad)
        out = Array.new(oh * ow * in_ch, 0)
        oh.times do |oy|
          ow.times do |ox|
            dst_off = (oy * ow + ox) * in_ch
            in_ch.times do |c|
              best = 0
              k.times do |ky|
                iy = oy * s + ky - pad
                next if iy < 0 || iy >= lay.h

                k.times do |kx|
                  ix = ox * s + kx - pad
                  next if ix < 0 || ix >= lay.w

                  v = act[(iy * lay.w + ix) * in_ch + c] & 0xFF
                  best = v if v > best
                end
              end
              out[dst_off + c] = job.kind == "pool" ? best : rescale_u8.call(best, job.exp)
            end
          end
        end
        return out.pack("C*")
      when "gap"
        out = Array.new(in_ch, 0)
        in_ch.times do |c|
          sum = 0
          lay.pixels.times { |px| sum += (act[px * in_ch + c] & 0xFF) - 128 }
          out[c] = clamp_i8(rse(sum, job.shift)) + 128
        end
        return out.pack("C*")
      when "bmul"
        b_same = resid.length == act.length
        out = Array.new(act.length, 0)
        lay.pixels.times do |px|
          in_ch.times do |c|
            a_v = (act[px * in_ch + c] & 0xFF) - 128
            b_v = ((b_same ? resid[px * in_ch + c] : resid[c]) & 0xFF) - 128
            out[px * in_ch + c] = clamp_i8(rse(a_v * b_v, job.shift)) + 128
          end
        end
        return out.pack("C*")
      when "avgpool"
        k = job.factor
        s = job.stride
        out = Array.new(oh * ow * in_ch, 0)
        oh.times do |oy|
          ow.times do |ox|
            dst_off = (oy * ow + ox) * in_ch
            in_ch.times do |c|
              sum = 0
              k.times do |ky|
                k.times do |kx|
                  sum += (act[((oy * s + ky) * lay.w + (ox * s + kx)) * in_ch + c] & 0xFF) - 128
                end
              end
              out[dst_off + c] = clamp_i8(rse(sum, job.shift)) + 128
            end
          end
        end
        return out.pack("C*")
      when "d2s"
        f = job.factor
        nb_out = job.out_layout.nb
        oc_d2s = nb_out * TILE
        out = Array.new(oh * ow * oc_d2s, 0)
        lay.h.times do |y|
          lay.w.times do |x|
            src_off = (y * lay.w + x) * in_ch
            (f * f).times do |tap|
              ky, kx = tap.divmod(f)
              dst_off = ((y * f + ky) * ow + (x * f + kx)) * oc_d2s
              oc_d2s.times { |c| out[dst_off + c] = act[src_off + tap * oc_d2s + c] & 0xFF }
            end
          end
        end
        return out.pack("C*")
      when "cgather"
        p_cnt = lay.pixels
        oc_cg = job.chan_spec.length
        out = Array.new(p_cnt * oc_cg, 128)
        p_cnt.times do |px|
          job.chan_spec.each_with_index do |(which, ch), c|
            next if ch < 0

            src = which != 0 ? resid : act
            src_ch = (which != 0 ? job.b_layout : lay).channels
            out[px * oc_cg + c] = src[px * src_ch + ch] & 0xFF
          end
        end
        return out.pack("C*")
      when "dw"
        k = job.weight.kh
        padk = (k - 1) / 2
        s = job.stride
        out = Array.new(oh * ow * out_ch, 0)
        oh.times do |oy|
          ow.times do |ox|
            dst_off = (oy * ow + ox) * out_ch
            out_ch.times do |c|
              acc = job.bias[c]
              k.times do |ky|
                iy = oy * s + ky - padk
                next if iy < 0 || iy >= lay.h

                k.times do |kx|
                  ix = ox * s + kx - padk
                  next if ix < 0 || ix >= lay.w

                  raw = act[(iy * lay.w + ix) * in_ch + c]
                  xv = job.in_flip ? ((raw & 0xFF) - 128) : u8_to_i8(raw)
                  acc += xv * job.weight[c, 0, ky, kx]
                end
              end
              q = clamp_i8(rse(acc, job.shift))
              q = 0 if job.relu && q < 0
              q = job.clamp if q > job.clamp
              out[dst_off + c] = job.out_flip ? (q + 128) : (q & 0xFF)
            end
          end
        end
        return out.pack("C*")
      when "conv"
        oc = job.weight.oc
        ic = job.weight.ic
        kh = job.weight.kh
        kw = job.weight.kw
        s = job.stride
        pad = job.pad.nil? ? (kh / 2) : job.pad
        out = Array.new(oh * ow * oc, 0)
        oh.times do |oy|
          ow.times do |ox|
            px = oy * ow + ox
            dst_off = px * oc
            oc.times do |o|
              acc = job.bias[o]
              kh.times do |ky|
                iy = oy * s + ky - pad
                next if iy < 0 || iy >= lay.h

                kw.times do |kx|
                  ix = ox * s + kx - pad
                  next if ix < 0 || ix >= lay.w

                  src_off = (iy * lay.w + ix) * ic
                  ic.times do |i|
                    raw = act[src_off + i]
                    xv = job.in_flip ? ((raw & 0xFF) - 128) : u8_to_i8(raw)
                    acc += xv * job.weight[o, i, ky, kx]
                  end
                end
              end
              q = clamp_i8(rse(acc, job.shift))
              if job.res_mode != 0
                raw_r = resid[dst_off + o]
                rv = job.res_mode == 2 ? ((raw_r & 0xFF) - 128) : u8_to_i8(raw_r)
                common = job.ea < job.eb ? [-job.ea, 0].max : [-job.eb, 0].max
                total = (q << (job.ea + common)) + (rv << (job.eb + common))
                q = clamp_i8(rse(total, common))
              end
              q = 0 if job.relu && q < 0
              q = job.clamp if q > job.clamp
              out[dst_off + o] = job.out_flip ? (q + 128) : (q & 0xFF)
            end
          end
        end
        return out.pack("C*")
      else
        raise ArgumentError, "unsupported job kind: #{job.kind}"
      end
    end

    # Rewrite jobs' logical slot ids to a minimal set of reused physical arena slots.
    # Returns the physical slot count.
    def assign_slots(jobs, pinned: nil, keep: nil, mapping: nil)
      pinned_list = pinned.nil? ? [0] : pinned.dup
      last_use = {}
      jobs.each_with_index do |job, index|
        last_use[job.in_slot] = [last_use.fetch(job.in_slot, -1), index].max
        unless job.res_slot.nil?
          last_use[job.res_slot] = [last_use.fetch(job.res_slot, -1), index].max
        end
      end
      (keep || []).each { |logical| last_use[logical] = jobs.length }

      physical = {}
      pinned_list.each_with_index { |logical, i| physical[logical] = i }
      free = []
      count = pinned_list.length
      busy_until = {}
      pinned_list.length.times { |i| busy_until[i] = jobs.length }

      jobs.each_with_index do |job, index|
        [job.in_slot, job.res_slot].each do |logical|
          if !logical.nil? && !physical.key?(logical)
            raise ArgumentError, "slot #{logical} read before it is written"
          end
        end
        busy_until.each do |p_slot, until_idx|
          free << p_slot if until_idx < index && !free.include?(p_slot)
        end
        if !free.empty?
          p_slot = free.shift
        else
          p_slot = count
          count += 1
        end
        physical[job.out_slot] = p_slot
        busy_until[p_slot] = last_use.fetch(job.out_slot, index)
      end

      jobs.each do |job|
        job.in_slot = physical[job.in_slot]
        job.out_slot = physical[job.out_slot]
        job.res_slot = physical[job.res_slot] unless job.res_slot.nil?
      end
      mapping.merge!(physical) unless mapping.nil?
      count
    end

    def arena_slots(jobs)
      jobs.map { |j| [j.out_slot + j.out_span_slots, j.in_slot + 1].max }.max || 0
    end
  end
end
