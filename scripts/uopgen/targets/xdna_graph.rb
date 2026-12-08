# frozen_string_literal: true

# AMD XDNA2 (AIE2P / Strix Halo) QDQ Graph-to-Layer-Engine Compiler & Stem Im2col/Pool Planner.
#
# Ported from onnx-simplifier `scripts/xdna/layer_engine_graph.py` and `scripts/xdna/stem_pool.py`
# into pure Ruby (CRuby 3.x stdlib only, zero external dependencies).

module UopGen
  module XdnaGraph
    REGION_BYTES      = 512
    CORES             = 32
    SLOT_BYTES        = CORES * REGION_BYTES
    ENGINE_SLOT_BYTES = 4096
    DESC_BYTES        = 192
    TILE              = 8
    CHUNK_PIXELS      = 64

    POINTWISE_OPS = %w[
      Sigmoid Mul Add Sub Div Neg Relu Clip HardSwish HardSigmoid
      Tanh Erf Exp Softplus Mish Gelu LeakyRelu Abs Sqrt Reciprocal Identity
    ].freeze

    Layout = Struct.new(:nb, :nbc, :w, :h, :region_bytes) do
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

    Tensor = Struct.new(:slot, :layout, :scale, :zero, :host, :level, :channels, keyword_init: true) do
      def initialize(slot:, layout:, scale:, zero:, host: false, level: 0, channels: 0)
        super(slot: slot, layout: layout, scale: scale, zero: zero, host: host, level: level, channels: channels)
      end

      def ch
        channels > 0 ? channels : layout.nb * TILE
      end
    end

    Entry = Struct.new(:q_name, :float_name, :slot, :layout, :scale, :zero, :level, keyword_init: true)

    JobPlan = Struct.new(
      :name, :kind, :in_slot, :out_slot, :in_layout, :out_layout,
      :res_slot, :b_layout, :stride, :pad, :kernel_size, :shift,
      :relu, :clamp, :ea, :eb, :exp, :factor, :heads, :amm_t,
      :copy_spec, :chan_spec, :lut_ops, :oc, :ic, :host,
      keyword_init: true
    )

    Compiled = Struct.new(
      :host_jobs, :jobs, :input_name, :input_layout, :input_scale, :input_channels,
      :boundaries, :pinned, :entries, :levels, :dequant, :host_nodes, :slot_count,
      keyword_init: true
    )

    module_function

    def layout_for(channels, w, h)
      nb = (channels + TILE - 1) / TILE
      nbc = (nb + CORES - 1) / CORES
      Layout.new(nb, nbc, w, h, REGION_BYTES)
    end

    def align4(n)
      (n + 3) & ~3
    end

    def rint(val)
      f = val.to_f
      fl = f.floor
      frac = f - fl
      if frac > 0.5
        fl + 1
      elsif frac < 0.5
        fl
      else
        fl.even? ? fl : fl + 1
      end
    end

    def rse(val, shift)
      return val if shift <= 0

      scale = (1 << shift).to_f
      mag = val.abs / scale
      r = rint(mag)
      val < 0 ? -r : r
    end

    def clamp_i8(v)
      return -128 if v < -128
      return 127 if v > 127

      v
    end

    def pow2_shift(ratio, label)
      r = ratio.to_f
      raise ArgumentError, "#{label}: non-positive scale ratio #{ratio}" if r <= 0.0

      shift = Math.log2(r).round
      if shift < 0 || (r - (2.0**shift)).abs > (2.0**shift) * 1e-6
        raise ArgumentError, "#{label}: scale ratio #{ratio} is not a non-negative power of two"
      end

      shift
    end

    def pow2_exp(ratio, label)
      r = ratio.to_f
      raise ArgumentError, "#{label}: non-positive ratio #{ratio}" if r <= 0.0

      e = Math.log2(r).round
      if (r - (2.0**e)).abs > (2.0**e) * 1e-6
        raise ArgumentError, "#{label}: ratio #{ratio} is not a power of two"
      end

      e
    end

    def attr_get(attrs, key, default = nil)
      return default unless attrs

      return attrs[key.to_sym] if attrs.key?(key.to_sym)
      return attrs[key.to_s] if attrs.key?(key.to_s)

      default
    end

    # =========================================================================
    # 1. Stem 7x7 Conv + ReLU + 3x3 MaxPool Im2col Planner & Emulator
    #    (from scripts/xdna/stem_pool.py)
    # =========================================================================

    # stem = { weights_shape: [oc, c, kh, kw], weights: flat_i8, bias: i32_arr,
    #          shift: int, in_scale: float, in_zero: 128, strides: [2, 2], pads: [3, 3, 3, 3] }
    def stem_geometry(stem, image_shape: [1, 3, 32, 32])
      _, channels, height, width = image_shape
      oc, _wc, kh, kw = stem[:weights_shape]
      sh, sw = stem[:strides] || [2, 2]
      pads = stem[:pads] || [kh / 2, kw / 2, kh / 2, kw / 2]
      oh = (height + pads[0] + pads[2] - kh) / sh + 1
      ow = (width + pads[1] + pads[3] - kw) / sw + 1
      k = channels * kh * kw
      k_pad = ((k + 7) / 8) * 8
      pixels = oh * ow
      {
        k: k,
        k_pad: k_pad,
        oh: oh,
        ow: ow,
        pixels: pixels,
        chunks: pixels / CHUNK_PIXELS,
        out_channels: oc
      }
    end

    # int32[48] descriptor for fused_stem_chunk (field layout: blocked_stage.rt_descriptor).
    def stem_descriptor(stem, image_shape: [1, 3, 32, 32])
      g = stem_geometry(stem, image_shape: image_shape)
      desc = Array.new(DESC_BYTES / 4, 0)
      desc[3] = stem[:shift].to_i # D_SKIPSHIFT
      [CHUNK_PIXELS, 1, g[:k_pad], 8, g[:out_channels], CHUNK_PIXELS, 1, 1, 1].each_with_index do |v, i|
        desc[6 + i] = v
      end
      desc[32] = align4(g[:out_channels] * g[:k_pad]) # D_SKBIAS
      desc[36] = g[:out_channels] / 8                 # D_NBS
      desc
    end

    def stem_slot_bytes(stem, image_shape: [1, 3, 32, 32])
      g = stem_geometry(stem, image_shape: image_shape)
      DESC_BYTES + align4(g[:out_channels] * g[:k_pad]) + g[:out_channels] * 4
    end

    # Quantize, pad, im2col, and block NCHW float image into [chunk][kb][64 px][8] uint8 bytes.
    def stem_im2col_chunks(image_nchw, stem, image_shape: [1, 3, 32, 32])
      _, ch, h, w = image_shape
      _, _wc, kh, kw = stem[:weights_shape]
      sh, sw = stem[:strides] || [2, 2]
      pt, pl = (stem[:pads] || [kh / 2, kw / 2, kh / 2, kw / 2])[0, 2]
      g = stem_geometry(stem, image_shape: image_shape)
      in_scale = stem[:in_scale].to_f
      in_zero = (stem[:in_zero] || 128).to_i

      # Quantize image to uint8
      q_img = image_nchw.map do |v|
        q = rint(v.to_f / in_scale) + in_zero
        q < 0 ? 0 : (q > 255 ? 255 : q)
      end

      # Build im2col rows: [pixels][k_pad]
      cols = Array.new(g[:pixels]) { Array.new(g[:k_pad], in_zero) }
      g[:oh].times do |oy|
        g[:ow].times do |ox|
          row = cols[oy * g[:ow] + ox]
          idx = 0
          ch.times do |c|
            kh.times do |ky|
              iy = oy * sh + ky - pt
              kw.times do |kx|
                ix = ox * sw + kx - pl
                if iy >= 0 && iy < h && ix >= 0 && ix < w
                  row[idx] = q_img[(c * h + iy) * w + ix]
                end
                idx += 1
              end
            end
          end
        end
      end

      # Pack into [chunk][kb][CHUNK_PIXELS][8]
      kb = g[:k_pad] / 8
      out = []
      g[:chunks].times do |c_idx|
        base = c_idx * CHUNK_PIXELS
        kb.times do |b|
          CHUNK_PIXELS.times do |px|
            row = cols[base + px]
            8.times { |lane| out << row[b * 8 + lane] }
          end
        end
      end
      out.pack("C*")
    end

    # Pure-Ruby integer emulation of stem Conv + ReLU + 3x3 stride-2 MaxPool -> uint8 [OC][OH/2][OW/2].
    def emulate_stem(image_nchw, stem, image_shape: [1, 3, 32, 32])
      g = stem_geometry(stem, image_shape: image_shape)
      chunk_bytes = stem_im2col_chunks(image_nchw, stem, image_shape: image_shape).bytes
      kb = g[:k_pad] / 8
      per = kb * CHUNK_PIXELS * 8
      oc = g[:out_channels]
      k = g[:k]
      k_pad = g[:k_pad]
      w_flat = stem[:weights]
      bias = stem[:bias]
      shift = stem[:shift].to_i

      conv = Array.new(g[:pixels] * oc, 128)
      g[:chunks].times do |c_idx|
        base_byte = c_idx * per
        CHUNK_PIXELS.times do |px|
          # Reconstruct row [k_pad]
          x_row = Array.new(k_pad, 0)
          kb.times do |b|
            off = base_byte + (b * CHUNK_PIXELS + px) * 8
            8.times { |lane| x_row[b * 8 + lane] = chunk_bytes[off + lane] - 128 }
          end
          dst_px = c_idx * CHUNK_PIXELS + px
          oc.times do |o|
            acc = bias[o]
            w_off = o * k
            k.times { |ki| acc += x_row[ki] * w_flat[w_off + ki] }
            q = clamp_i8(rse(acc, shift))
            q = 0 if q < 0
            conv[dst_px * oc + o] = q + 128
          end
        end
      end

      # 3x3 stride-2 pad-1 MaxPool over [OH][OW][OC] -> NCHW [OC][OH/2][OW/2]
      oh = g[:oh]
      ow = g[:ow]
      poh = oh / 2
      pow = ow / 2
      pooled = Array.new(oc * poh * pow, 0)
      oc.times do |c|
        poh.times do |oy|
          pow.times do |ox|
            best = 0
            3.times do |ky|
              iy = oy * 2 + ky - 1
              next if iy < 0 || iy >= oh

              3.times do |kx|
                ix = ox * 2 + kx - 1
                next if ix < 0 || ix >= ow

                v = conv[(iy * ow + ix) * oc + c]
                best = v if v > best
              end
            end
            pooled[(c * poh + oy) * pow + ox] = best
          end
        end
      end
      { shape: [1, oc, poh, pow], data: pooled.pack("C*") }
    end

    # Return indices of all non-Constant transitive producers of `value_name`.
    def stem_nodes(nodes, value_name)
      producers = {}
      nodes.each_with_index do |node, idx|
        (node[:outputs] || []).each { |o| producers[o] = idx }
      end
      seen = {}
      stack = [value_name]
      until stack.empty?
        idx = producers[stack.pop]
        next if idx.nil? || seen[idx]

        seen[idx] = true
        (nodes[idx][:inputs] || []).each { |inp| stack << inp if inp && !inp.empty? }
      end
      seen.keys.reject { |i| nodes[i][:op_type] == "Constant" }.sort
    end

    # =========================================================================
    # 2. General QDQ Graph -> Layer-Engine Job Compiler
    #    (from scripts/xdna/layer_engine_graph.py)
    # =========================================================================

    def assign_slots(jobs, pinned: [0], keep: [], mapping: nil)
      last_use = {}
      jobs.each_with_index do |job, idx|
        last_use[job.in_slot] = [last_use.fetch(job.in_slot, -1), idx].max
        unless job.res_slot.nil?
          last_use[job.res_slot] = [last_use.fetch(job.res_slot, -1), idx].max
        end
      end
      keep.each { |logical| last_use[logical] = jobs.length }

      physical = {}
      pinned.each_with_index { |logical, i| physical[logical] = i }
      free = []
      count = pinned.length
      busy_until = {}
      pinned.length.times { |i| busy_until[i] = jobs.length }

      jobs.each_with_index do |job, idx|
        [job.in_slot, job.res_slot].each do |logical|
          if !logical.nil? && !physical.key?(logical)
            raise ArgumentError, "slot #{logical} read before it is written"
          end
        end
        busy_until.each do |p_slot, until_idx|
          free << p_slot if until_idx < idx && !free.include?(p_slot)
        end
        p_slot = free.empty? ? (count += 1; count - 1) : free.shift
        physical[job.out_slot] = p_slot
        busy_until[p_slot] = last_use.fetch(job.out_slot, idx)
      end

      jobs.each do |job|
        job.in_slot = physical[job.in_slot]
        job.out_slot = physical[job.out_slot]
        job.res_slot = physical[job.res_slot] unless job.res_slot.nil?
      end
      mapping.merge!(physical) unless mapping.nil?
      count
    end

    # Compile a QDQ graph Hash into host jobs, device jobs, entries, boundaries, and host tail.
    #
    # graph = {
    #   input_name: "x",
    #   input_shape: [1, C, H, W],
    #   outputs: ["y"],
    #   nodes: [ { op_type:, name:, inputs: [...], outputs: [...], attrs: {} }, ... ],
    #   initializers: { name => { shape: [...], value: scalar_or_array } },
    #   shapes: { tensor_name => [N, C, H, W] }
    # }
    def compile_graph(graph, reuse_slots: true)
      init = {}
      (graph[:initializers] || {}).each { |k, v| init[k] = v }
      alias_map = {}
      raw_nodes = graph[:nodes] || []
      raw_nodes.each do |n|
        if n[:op_type] == "Constant" && n[:outputs] && !n[:outputs].empty?
          init[n[:outputs][0]] = { value: attr_get(n[:attrs], :value) }
        elsif n[:op_type] == "Identity" && n[:inputs] && n[:outputs]
          src = n[:inputs][0]
          init[n[:outputs][0]] = init[src] if init.key?(src)
          alias_map[n[:outputs][0]] = alias_map.fetch(src, src)
        end
      end

      res = ->(name) { alias_map.fetch(name, name) }
      nodes = raw_nodes.reject { |n| %w[Constant Identity].include?(n[:op_type]) }
      producers = {}
      consumers = Hash.new { |h, k| h[k] = [] }
      nodes.each do |n|
        (n[:outputs] || []).each { |o| producers[res.call(o)] = n }
        (n[:inputs] || []).each { |i| consumers[res.call(i)] << n if i && !i.empty? }
      end

      scalar_val = lambda do |name|
        entry = init[res.call(name)]
        raise ArgumentError, "missing initializer #{name}" unless entry

        v = entry.is_a?(Hash) ? entry[:value] : entry
        v.is_a?(Array) ? v[0] : v
      end

      shape_of_init = lambda do |name|
        entry = init[res.call(name)]
        return nil unless entry

        entry.is_a?(Hash) ? entry[:shape] : nil
      end

      qp = lambda do |node|
        [scalar_val.call(node[:inputs][1]).to_f, scalar_val.call(node[:inputs][2]).to_i]
      end

      input_name = graph[:input_name]
      _, channels, height, width = graph[:input_shape]
      padded_channels = ((channels + 7) / 8) * 8
      shapes = graph[:shapes] || {}

      first_q = nodes.find { |n| n[:op_type] == "QuantizeLinear" && res.call(n[:inputs][0]) == input_name }
      if first_q
        s0, z0 = qp.call(first_q)
        in_layout = layout_for(padded_channels, width, height)
        tensors = { res.call(first_q[:outputs][0]) => Tensor.new(slot: 0, layout: in_layout, scale: s0, zero: z0, host: true, channels: channels) }
        handled = { first_q[:name] => true }
        hlevel = {}
      else
        s0 = 1.0
        in_layout = nil
        tensors = {}
        handled = {}
        hlevel = { input_name => 0 }
      end

      jobs = []
      host_jobs = []
      entries = []
      host_nodes = []
      slot_counter = 1
      cur_level = 0

      new_slot = lambda do
        s = slot_counter
        slot_counter += 1
        s
      end

      add_job = lambda do |job, force_host = false|
        is_host = force_host
        is_host = true if job.out_layout.nbc * job.out_layout.pixels * 8 > REGION_BYTES
        [job.in_layout, job.b_layout].compact.each do |l|
          is_host = true if l.nb * l.w * l.h * 8 > SLOT_BYTES
        end
        if is_host
          on_host = { 0 => true }
          host_jobs.each { |hj| on_host[hj.out_slot] = true }
          unless on_host[job.in_slot] && (job.res_slot.nil? || on_host[job.res_slot])
            raise ArgumentError, "#{job.name}: output map too large for engine but input is not a host tensor"
          end

          ol = job.out_layout
          job.out_layout = Layout.new(ol.nb, 1, ol.w, ol.h, ol.pixels * 8)
          job.host = true
          host_jobs << job
        else
          job.host = false
          jobs << job
        end
        job
      end

      register = lambda do |q_out, job, scale, zero, ch = 0|
        tensors[res.call(q_out)] = Tensor.new(
          slot: job.out_slot,
          layout: job.out_layout,
          scale: scale,
          zero: zero,
          host: job.host,
          level: cur_level,
          channels: ch
        )
      end

      split_dw = lambda do |job, ksz|
        max_nbc = (ENGINE_SLOT_BYTES - DESC_BYTES) / (ksz * ksz * 64 + TILE * 4)
        nb = job.in_layout.nb
        nbc_needed = (nb + CORES - 1) / CORES
        parts = (nbc_needed + max_nbc - 1) / max_nbc
        return add_job.call(job) if parts <= 1

        per = (nb + parts - 1) / parts
        outs = []
        lo = 0
        while lo < nb
          hi = [lo + per, nb].min
          spec = (lo...hi).map { |g| [0, g, 0] }
          sl_lay = layout_for((hi - lo) * 8, job.in_layout.w, job.in_layout.h)
          sl = add_job.call(JobPlan.new(
            name: "#{job.name}:slice#{lo}", kind: "copy", in_slot: job.in_slot,
            out_slot: new_slot.call, in_layout: job.in_layout, out_layout: sl_lay,
            copy_spec: spec, oc: (hi - lo) * 8
          ))
          part_lay = layout_for((hi - lo) * 8, job.out_layout.w, job.out_layout.h)
          part = add_job.call(JobPlan.new(
            name: "#{job.name}:#{lo}", kind: "dw", in_slot: sl.out_slot,
            out_slot: new_slot.call, in_layout: sl.out_layout, out_layout: part_lay,
            stride: job.stride, kernel_size: ksz, shift: job.shift, relu: job.relu,
            clamp: job.clamp, oc: (hi - lo) * 8
          ))
          outs << part
          lo = hi
        end
        cur_j = outs[0]
        outs[1..].each do |nxt|
          spec = (0...cur_j.out_layout.nb).map { |g| [0, g, 0] } +
                 (0...nxt.out_layout.nb).map { |g| [1, g, 0] }
          ch_cat = spec.length * 8
          cat_lay = layout_for(ch_cat, cur_j.out_layout.w, cur_j.out_layout.h)
          cur_j = add_job.call(JobPlan.new(
            name: "#{job.name}:cat#{spec.length}", kind: "copy", in_slot: cur_j.out_slot,
            out_slot: new_slot.call, res_slot: nxt.out_slot, in_layout: cur_j.out_layout,
            b_layout: nxt.out_layout, out_layout: cat_lay, copy_spec: spec, oc: ch_cat
          ))
        end
        cur_j
      end

      enter = lambda do |q_node|
        fin = res.call(q_node[:inputs][0])
        q_out = res.call(q_node[:outputs][0])
        return if tensors.key?(q_out)

        dq = producers[fin]
        if dq && dq[:op_type] == "DequantizeLinear" && tensors.key?(res.call(dq[:inputs][0]))
          src = tensors[res.call(dq[:inputs][0])]
          scale, zero = qp.call(q_node)
          return if zero != 128 || src.zero != 128

          if scale == src.scale
            tensors[q_out] = src
            return
          end
          exp = pow2_exp(src.scale / scale, "requantize")
          spec = (0...src.layout.nb).map { |g| [0, g, exp] }
          job = add_job.call(JobPlan.new(
            name: q_node[:name], kind: "copy", in_slot: src.slot, out_slot: new_slot.call,
            in_layout: src.layout, out_layout: src.layout, copy_spec: spec, oc: src.layout.channels
          ))
          cur_level = [cur_level, src.level].max
          register.call(q_out, job, scale, zero, src.channels)
          return
        end

        return unless hlevel.key?(fin)

        dims = shapes[fin]
        return unless dims && dims.length == 4 && dims[0] == 1 && (dims[1] % 8 == 0)

        lay = layout_for(dims[1], dims[3], dims[2])
        return if lay.nbc * lay.pixels * 8 > REGION_BYTES

        scale, zero = qp.call(q_node)
        slot = new_slot.call
        lvl = hlevel[fin] + 1
        entries << Entry.new(q_name: q_out, float_name: fin, slot: slot, layout: lay, scale: scale, zero: zero, level: lvl)
        tensors[q_out] = Tensor.new(slot: slot, layout: lay, scale: scale, zero: zero, host: true, level: lvl)
      end

      dq_source = lambda do |name|
        node = producers[res.call(name)]
        raise ArgumentError, "#{name}: expected a DequantizeLinear activation" unless node && node[:op_type] == "DequantizeLinear"

        q_in = res.call(node[:inputs][0])
        enter.call(producers[q_in]) unless tensors.key?(q_in)
        t = tensors[q_in]
        raise ArgumentError, "#{name}: missing engine tensor for #{q_in}" unless t

        cur_level = [cur_level, t.level].max
        t
      end

      mark_host = lambda do |node|
        lvl = (node[:inputs] || []).map do |i|
          next 0 if i.nil? || i.empty? || init.key?(res.call(i))

          hlevel.fetch(res.call(i), 0)
        end.max || 0
        (node[:outputs] || []).each { |o| hlevel[res.call(o)] = lvl }
        host_nodes << [node[:name], node[:op_type], lvl]
      end

      # Pre-pass: detect ShuffleNet channel-shuffle (DQ -> Reshape -> Transpose[0,2,1,3,4] -> Reshape -> Q)
      pending_shuffle = {}
      nodes.each do |node|
        next unless node[:op_type] == "Reshape"

        t = producers[res.call(node[:inputs][0])]
        next unless t && t[:op_type] == "Transpose" && attr_get(t[:attrs], :perm) == [0, 2, 1, 3, 4]

        r1 = producers[res.call(t[:inputs][0])]
        next unless r1 && r1[:op_type] == "Reshape"

        src_dq = producers[res.call(r1[:inputs][0])]
        tails = consumers[res.call(node[:outputs][0])]
        next unless src_dq && src_dq[:op_type] == "DequantizeLinear" &&
                    tails.length == 1 && tails[0][:op_type] == "QuantizeLinear"

        sh_entry = init[res.call(r1[:inputs][1])]
        next unless sh_entry

        sh_vals = sh_entry.is_a?(Hash) ? sh_entry[:value] : sh_entry
        next unless sh_vals.is_a?(Array) && sh_vals.length >= 2

        pending_shuffle[node[:name]] = { dq: src_dq[:outputs][0], groups: sh_vals[1].to_i, q: tails[0] }
        handled[t[:name]] = true
        handled[r1[:name]] = true
      end

      # Main graph lowering loop
      nodes.each do |node|
        cur_level = 0
        next if handled[node[:name]]

        op = node[:op_type]
        inps = node[:inputs] || []
        outs = node[:outputs] || []
        attrs = node[:attrs] || {}

        if op == "Reshape" && pending_shuffle.key?(node[:name])
          info = pending_shuffle[node[:name]]
          src = dq_source.call(info[:dq])
          out_scale, out_zero = qp.call(info[:q])
          c_total = src.ch
          groups = info[:groups]
          per = c_total / groups
          cspec = (0...c_total).map { |k| [0, (k % groups) * per + (k / groups)] }
          job = add_job.call(JobPlan.new(
            name: node[:name], kind: "cgather", in_slot: src.slot, out_slot: new_slot.call,
            in_layout: src.layout, out_layout: layout_for(c_total, src.layout.w, src.layout.h),
            chan_spec: cspec, oc: c_total
          ))
          register.call(info[:q][:outputs][0], job, out_scale, out_zero, c_total)
          handled[info[:q][:name]] = true
          next
        end

        if op == "DequantizeLinear"
          if tensors.key?(res.call(inps[0]))
            hlevel[res.call(outs[0])] = tensors[res.call(inps[0])].level
          else
            mark_host.call(node)
          end
          next
        end

        if op == "QuantizeLinear"
          enter.call(node)
          mark_host.call(node) unless tensors.key?(res.call(outs[0]))
          next
        end

        if op == "Conv"
          src = dq_source.call(inps[0])
          w_dq = producers[res.call(inps[1])]
          w_scale = scalar_val.call(w_dq[:inputs][1]).to_f
          w_shape = shape_of_init.call(w_dq[:inputs][0]) || [src.ch, src.ch, 1, 1]
          oc, ic, kh, _kw = w_shape
          stride = (attr_get(attrs, :strides, [1, 1]))[0].to_i
          group = attr_get(attrs, :group, 1).to_i
          pads = attr_get(attrs, :pads)
          pad = pads ? pads[0].to_i : (kh / 2)

          # Follow optional Relu / Clip / Add epilogue to the closing QuantizeLinear
          tail_val = outs[0]
          relu = false
          clamp = 127
          res_tensor = nil
          after = consumers[res.call(tail_val)]
          if after.length == 1 && after[0][:op_type] == "Add"
            add_n = after[0]
            other_in = add_n[:inputs].find { |i| res.call(i) != res.call(tail_val) }
            if other_in && producers[res.call(other_in)]&.dig(:op_type) == "DequantizeLinear"
              res_tensor = dq_source.call(other_in)
              handled[add_n[:name]] = true
              tail_val = add_n[:outputs][0]
              after = consumers[res.call(tail_val)]
            end
          end
          if after.length == 1 && %w[Relu Clip].include?(after[0][:op_type])
            act_n = after[0]
            relu = true
            if act_n[:op_type] == "Clip" && act_n[:inputs].length >= 3 && init.key?(res.call(act_n[:inputs][2]))
              clip_max = scalar_val.call(act_n[:inputs][2]).to_f
              clamp = clip_max # converted to int8 after reading out_scale below
            end
            handled[act_n[:name]] = true
            tail_val = act_n[:outputs][0]
            after = consumers[res.call(tail_val)]
          end

          q_out_node = after.find { |c| c[:op_type] == "QuantizeLinear" }
          if q_out_node
            out_scale, out_zero = qp.call(q_out_node)
            handled[q_out_node[:name]] = true
            shift = pow2_shift(out_scale / (src.scale * w_scale), "#{node[:name]} conv shift")
            clamp_i = clamp.is_a?(Float) ? [rint(clamp / out_scale), 127].min : clamp
            oh = (src.layout.h + 2 * pad - kh) / stride + 1
            ow = (src.layout.w + 2 * pad - kh) / stride + 1
            oc_pad = ((oc + 7) / 8) * 8
            out_lay = layout_for(oc_pad, ow, oh)
            is_dw = group > 1 && group == oc && ic == 1
            ea = res_tensor ? 0 : 0
            eb = res_tensor ? pow2_exp(res_tensor.scale / out_scale, "#{node[:name]} residual") : 0
            job = JobPlan.new(
              name: node[:name], kind: is_dw ? "dw" : "conv",
              in_slot: src.slot, out_slot: new_slot.call,
              in_layout: src.layout, out_layout: out_lay,
              res_slot: res_tensor&.slot, b_layout: res_tensor&.layout,
              stride: stride, pad: pad, kernel_size: kh, shift: shift,
              relu: relu, clamp: clamp_i, ea: ea, eb: eb, oc: oc, ic: ic
            )
            emitted = is_dw ? split_dw.call(job, kh) : add_job.call(job)
            register.call(q_out_node[:outputs][0], emitted, out_scale, out_zero, oc)
            next
          end
        end

        if op == "Add" && inps.all? { |i| producers[res.call(i)]&.dig(:op_type) == "DequantizeLinear" }
          a_t = dq_source.call(inps[0])
          b_t = dq_source.call(inps[1])
          tail_val = outs[0]
          relu = false
          after = consumers[res.call(tail_val)]
          if after.length == 1 && after[0][:op_type] == "Relu"
            relu = true
            handled[after[0][:name]] = true
            tail_val = after[0][:outputs][0]
            after = consumers[res.call(tail_val)]
          end
          q_n = after.find { |c| c[:op_type] == "QuantizeLinear" }
          if q_n
            out_scale, out_zero = qp.call(q_n)
            handled[q_n[:name]] = true
            ea = pow2_exp(a_t.scale / out_scale, "#{node[:name]} add ea")
            eb = pow2_exp(b_t.scale / out_scale, "#{node[:name]} add eb")
            job = add_job.call(JobPlan.new(
              name: node[:name], kind: "add", in_slot: a_t.slot, out_slot: new_slot.call,
              res_slot: b_t.slot, in_layout: a_t.layout, b_layout: b_t.layout,
              out_layout: a_t.layout, ea: ea, eb: eb, relu: relu, oc: a_t.ch
            ))
            register.call(q_n[:outputs][0], job, out_scale, out_zero, a_t.channels)
            next
          end
        end

        if op == "MaxPool" && producers[res.call(inps[0])]&.dig(:op_type) == "DequantizeLinear"
          src = dq_source.call(inps[0])
          q_n = consumers[res.call(outs[0])].find { |c| c[:op_type] == "QuantizeLinear" }
          if q_n
            out_scale, out_zero = qp.call(q_n)
            handled[q_n[:name]] = true
            ks = (attr_get(attrs, :kernel_shape, [2, 2]))[0].to_i
            st = (attr_get(attrs, :strides, [ks, ks]))[0].to_i
            pads = attr_get(attrs, :pads)
            pad = pads ? pads[0].to_i : ((ks - 1) / 2)
            oh = (src.layout.h + 2 * pad - ks) / st + 1
            ow = (src.layout.w + 2 * pad - ks) / st + 1
            job = add_job.call(JobPlan.new(
              name: node[:name], kind: "maxpool", in_slot: src.slot, out_slot: new_slot.call,
              in_layout: src.layout, out_layout: layout_for(src.layout.channels, ow, oh),
              factor: ks, stride: st, pad: pad, exp: pow2_exp(src.scale / out_scale, "#{node[:name]} maxpool"),
              oc: src.ch
            ))
            register.call(q_n[:outputs][0], job, out_scale, out_zero, src.channels)
            next
          end
        end

        if op == "GlobalAveragePool" && producers[res.call(inps[0])]&.dig(:op_type) == "DequantizeLinear"
          src = dq_source.call(inps[0])
          q_n = consumers[res.call(outs[0])].find { |c| c[:op_type] == "QuantizeLinear" }
          if q_n
            out_scale, out_zero = qp.call(q_n)
            handled[q_n[:name]] = true
            shift = Math.log2((out_scale * src.layout.pixels) / src.scale).round
            job = add_job.call(JobPlan.new(
              name: node[:name], kind: "gap", in_slot: src.slot, out_slot: new_slot.call,
              in_layout: src.layout, out_layout: layout_for(src.layout.channels, 1, 1),
              shift: shift, oc: src.ch
            ))
            register.call(q_n[:outputs][0], job, out_scale, out_zero, src.channels)
            next
          end
        end

        if op == "Concat" && inps.length == 2 && inps.all? { |i| producers[res.call(i)]&.dig(:op_type) == "DequantizeLinear" }
          a_t = dq_source.call(inps[0])
          b_t = dq_source.call(inps[1])
          q_n = consumers[res.call(outs[0])].find { |c| c[:op_type] == "QuantizeLinear" }
          if q_n
            out_scale, out_zero = qp.call(q_n)
            handled[q_n[:name]] = true
            ea = pow2_exp(a_t.scale / out_scale, "#{node[:name]} concat a")
            eb = pow2_exp(b_t.scale / out_scale, "#{node[:name]} concat b")
            spec = (0...a_t.layout.nb).map { |g| [0, g, ea] } + (0...b_t.layout.nb).map { |g| [1, g, eb] }
            oc_cat = spec.length * 8
            job = add_job.call(JobPlan.new(
              name: node[:name], kind: "copy", in_slot: a_t.slot, out_slot: new_slot.call,
              res_slot: b_t.slot, in_layout: a_t.layout, b_layout: b_t.layout,
              out_layout: layout_for(oc_cat, a_t.layout.w, a_t.layout.h), copy_spec: spec, oc: oc_cat
            ))
            register.call(q_n[:outputs][0], job, out_scale, out_zero, a_t.ch + b_t.ch)
            next
          end
        end

        # Pointwise unary / SiLU chain between DQ and Q -> single 256-byte LUT job
        if POINTWISE_OPS.include?(op) && producers[res.call(inps[0])]&.dig(:op_type) == "DequantizeLinear"
          src = dq_source.call(inps[0])
          chain = [node]
          tail = outs[0]
          after = consumers[res.call(tail)]
          # Detect Sigmoid -> Mul (SiLU)
          if op == "Sigmoid" && after.length == 1 && after[0][:op_type] == "Mul" &&
             (after[0][:inputs] || []).any? { |i| res.call(i) == res.call(inps[0]) }
            chain << after[0]
            tail = after[0][:outputs][0]
            after = consumers[res.call(tail)]
          end
          q_n = after.find { |c| c[:op_type] == "QuantizeLinear" }
          if q_n
            out_scale, out_zero = qp.call(q_n)
            chain.each { |cn| handled[cn[:name]] = true }
            handled[q_n[:name]] = true
            job = add_job.call(JobPlan.new(
              name: node[:name], kind: "lut", in_slot: src.slot, out_slot: new_slot.call,
              in_layout: src.layout, out_layout: src.layout,
              lut_ops: chain.map { |cn| cn[:op_type] }, oc: src.ch
            ))
            register.call(q_n[:outputs][0], job, out_scale, out_zero, src.channels)
            next
          end
        end

        # Otherwise: host tail op
        mark_host.call(node)
      end

      # Identify boundary tensors (engine tensors consumed by host nodes or graph outputs)
      boundaries = {}
      dequant = {}
      graph_outs = (graph[:outputs] || []).each_with_object({}) { |o, h| h[o] = true }
      tensors.each do |q_name, t|
        next if t.host && host_jobs.none? { |hj| hj.out_slot == t.slot } && entries.none? { |e| e.slot == t.slot }

        consumers[q_name].each do |c|
          next unless c[:op_type] == "DequantizeLinear"

          dq_out = res.call(c[:outputs][0])
          if graph_outs[dq_out] || consumers[dq_out].any? { |cc| host_nodes.any? { |hn| hn[0] == cc[:name] } }
            boundaries[q_name] = t
            dequant[q_name] = [dq_out, t.scale]
          end
        end
      end

      pinned = ([0] + host_jobs.map(&:out_slot) + entries.map(&:slot)).uniq
      keep = boundaries.values.map(&:slot).uniq
      slot_count = pinned.length
      if reuse_slots && !jobs.empty?
        mapping = {}
        slot_count = assign_slots(jobs, pinned: pinned, keep: keep, mapping: mapping)
        boundaries.each_value { |t| t.slot = mapping[t.slot] if mapping.key?(t.slot) }
      end

      levels = ([1] + entries.map { |e| e.level + 1 } + host_nodes.map { |hn| hn[2] + 1 }).max

      Compiled.new(
        host_jobs: host_jobs,
        jobs: jobs,
        input_name: input_name,
        input_layout: in_layout,
        input_scale: s0,
        input_channels: channels,
        boundaries: boundaries,
        pinned: pinned,
        entries: entries,
        levels: levels,
        dequant: dequant,
        host_nodes: host_nodes,
        slot_count: slot_count
      )
    end
  end
end
