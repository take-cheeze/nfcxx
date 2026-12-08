# frozen_string_literal: true
# Axera AX650 NPU codegen in Ruby, consuming UopGen::Graph (nfcuop::graph_json).
#
# Ports the Pulsar-free AX650 codegen components from onnx-simplifier/scripts/axera/:
#   - ScheduleIR graph partitioning & 64-byte aligned arena planning (schedule_ir.py, graph_generator.py)
#   - Per-channel symmetric INT8 & llm_build weight quantization (emitter.py)
#   - DMA tile-table & Q15 scale-ratio predictors (dma_tile_predict.py, add_tile_predict.py,
#     elementwise_two_input_tile_predict.py, transpose_tiled_params.py)
#   - TENG float32 register scale encoding (elementwise_scale_emit.py)
#   - MCode short-unit LZ77 codec, FlatBuffers manifest parser/validator, and MCodeProgram builder
#     (short_unit_codec.py, mcode.py, mcode_builder.py)
#   - MCode instruction codec and structural check (mcode.py: tokenize/decode/encode/check) in axera/mcode_codec.rb
#   - Reference-stream scale, zero-point and reg=8 pool patchers (tiny_emit.py) in axera/tiny_emit.rb
#   - Untiled Transpose field fitting and ReduceSum offsets (transpose_fields.py, reducesum_decode.py)
#     in axera/fields.rb
require "json"
require_relative "../graph"

module UopGen
  module Axera
    class Error < StandardError; end

    DTYPE_BYTES = {
      "bool" => 1, "int8" => 1, "int32" => 4, "float32" => 4, "int64" => 8, "float64" => 8
    }.freeze

    ONNX_ELEM_TYPE = {
      "float32" => 1, "int8" => 3, "int32" => 6, "int64" => 7, "bool" => 9, "float64" => 11
    }.freeze

    # Reproduces CPython 3's `list(set(values))` iteration order for non-negative integer keys.
    def self.cpython_set_order(values)
      cap = 8
      tab = Array.new(cap)
      used = 0

      insert_into = lambda do |t, mask, key|
        i = key & mask
        perturb = key
        loop do
          if t[i].nil?
            t[i] = key
            return true
          end
          return false if t[i] == key
          if i + 9 <= mask
            (1..9).each do |j|
              if t[i + j].nil?
                t[i + j] = key
                return true
              end
              return false if t[i + j] == key
            end
          end
          perturb >>= 5
          i = (i * 5 + 1 + perturb) & mask
        end
      end

      values.each do |key|
        used += 1 if insert_into.call(tab, cap - 1, key)
        if used * 5 >= cap * 3
          target = used > 50_000 ? used * 2 : used * 4
          new_cap = cap
          new_cap <<= 1 while new_cap <= target
          next_tab = Array.new(new_cap)
          tab.each { |k| insert_into.call(next_tab, new_cap - 1, k) unless k.nil? }
          tab = next_tab
          cap = new_cap
        end
      end

      tab.compact
    end

    def self.validate_static_shape!(shape, what)
      raise Error, "plan_axera: scalar/empty shape unsupported for #{what}" if shape.empty?
      shape.each { |d| raise Error, "plan_axera: non-positive dim for #{what}" if d <= 0 }
    end

    def self.classify_chain(node, real)
      case node.op
      when "NEG" then "Neg"
      when "SQRT" then "Sqrt"
      when "ADD" then "Add"
      when "SUB" then "Sub"
      when "MUL" then "Mul"
      when "FDIV" then "Div"
      when "MAX"
        node.src.any? { |s| s.op == "CONST" && s.value == 0 } ? "Relu" : "Max"
      when "CMPLT" then "Less"
      when "REDUCE_SUM"
        (node.src[0].op == "MUL" && !real[node.src[0]]) ? "MatMul" : "ReduceSum"
      when "REDUCE_MAX" then "ReduceMax"
      when "RESHAPE" then "Reshape"
      when "PERMUTE" then "Transpose"
      when "SHRINK" then "Slice"
      when "PAD" then "Pad"
      when "FLIP" then "Flip"
      when "CAST" then "Cast"
      when "WHERE" then "Where"
      else
        raise Error, "plan_axera: unsupported op #{node.op}"
      end
    end

    # First-fit 64-byte aligned arena allocator by descending size, matching schedule_ir.py / nfcuop_arena.
    def self.plan_arena(tensors, align = 64)
      sorted = tensors.sort_by { |t| [-t[:nbytes], t[:name]] }
      placed = []
      offsets = {}
      max_end = 0
      sorted.each do |t|
        sz = ((t[:nbytes] + align - 1) / align) * align
        sz = align if sz < 1
        overlapping = placed.select { |p| !(p[:last_kernel] < t[:first_kernel] || t[:last_kernel] < p[:first_kernel]) }
                            .sort_by { |p| p[:offset] }
        cand = 0
        overlapping.each do |p|
          break if cand + sz <= p[:offset]
          cand = p[:offset] + p[:aligned] if p[:offset] + p[:aligned] > cand
        end
        offsets[t[:name]] = cand
        placed << t.merge(offset: cand, aligned: sz)
        max_end = cand + sz if cand + sz > max_end
      end
      [offsets, max_end]
    end

    # Plans an AX650 ScheduleIR hash (schema_version: 1) from a UopGen::Graph.
    def self.plan(graph)
      raise Error, "plan_axera: no outputs" if graph.roots.empty?

      uses = Hash.new(0)
      graph.nodes.each { |u| u.src.each { |s| uses[s] += 1 } }
      is_root = {}
      graph.roots.each do |r|
        is_root[r] = true
        uses[r] += 1
      end

      vars = {}
      graph.nodes.each do |u|
        next unless u.op == "VAR"
        validate_static_shape!(u.shape, "Var #{u.name}")
        if vars[u.name] && vars[u.name] != u
          raise Error, "plan_axera: two variables named #{u.name} differ"
        end
        vars[u.name] = u
      end

      real = {}
      graph.nodes.each do |u|
        next if u.op == "CONST" || u.op == "VAR"
        if is_root[u] || UopGen::REDUCE.include?(u.op) || UopGen::MOVEMENT.include?(u.op) || uses[u] > 1
          real[u] = true
        elsif u.op == "MUL" && uses[u] == 1 && graph.nodes.any? { |c| c.op == "REDUCE_SUM" && c.src[0] == u }
          next
        else
          real[u] = true
        end
      end

      tensor_name = {}
      buffers = {}
      inputs = []
      outputs = []
      input_names = {}
      output_names = {}

      vars.keys.sort.each do |nm|
        v = vars[nm]
        nb = UopGen.numel(v.shape) * DTYPE_BYTES.fetch(v.dtype)
        spec = { name: nm, shape: v.shape, elem_type: ONNX_ELEM_TYPE.fetch(v.dtype), kind: "input", nbytes: nb }
        inputs << spec
        buffers[nm] = spec
        input_names[nm] = true
        tensor_name[v] = nm
      end

      graph.roots.each_with_index do |r, i|
        validate_static_shape!(r.shape, "output")
        oname = "out_#{i}"
        nb = UopGen.numel(r.shape) * DTYPE_BYTES.fetch(r.dtype)
        spec = { name: oname, shape: r.shape, elem_type: ONNX_ELEM_TYPE.fetch(r.dtype), kind: "output", nbytes: nb }
        outputs << spec
        unless tensor_name[r]
          tensor_name[r] = oname
          buffers[oname] = spec
          output_names[oname] = true
        end
      end

      t_idx = 0
      graph.nodes.each do |u|
        next unless real[u] && !tensor_name[u]
        validate_static_shape!(u.shape, u.op)
        nm = "t_#{t_idx}"
        t_idx += 1
        nb = UopGen.numel(u.shape) * DTYPE_BYTES.fetch(u.dtype)
        tensor_name[u] = nm
        buffers[nm] = { name: nm, shape: u.shape, elem_type: ONNX_ELEM_TYPE.fetch(u.dtype), kind: "intermediate", nbytes: nb }
      end

      kernels = []
      deps = []
      producer_kernel = {}
      k_idx = 0
      graph.nodes.each do |u|
        next unless real[u]
        validate_static_shape!(u.shape, u.op)
        chain = classify_chain(u, real)
        if %w[Add Sub Mul Div].include?(chain)
          if u.src[0].op == "CONST" || u.src[1].op == "CONST"
            raise Error, "plan_axera: #{chain} requires two live inputs (constant operand refused)"
          end
          if u.src[0].shape != u.src[1].shape
            raise Error, "plan_axera: #{chain} requires matching input shapes (broadcast refused)"
          end
        end

        srcs = chain == "MatMul" ? [u.src[0].src[0], u.src[0].src[1]] : u.src
        k_inputs = srcs.reject { |s| s.op == "CONST" }.map { |s| tensor_name.fetch(s) }
        kname = "k_#{k_idx}_#{chain}"
        k_idx += 1
        out_name = tensor_name.fetch(u)
        kernels << { name: kname, chain: chain, inputs: k_inputs, output: out_name, template: chain }
        k_inputs.each { |in_nm| deps << [producer_kernel[in_nm], kname] if producer_kernel[in_nm] }
        producer_kernel[out_name] = kname
      end

      prod_idx = {}
      use_idx = Hash.new { |h, k| h[k] = [] }
      kernels.each_with_index do |k, i|
        prod_idx[k[:output]] = i
        k[:inputs].each { |in_nm| use_idx[in_nm] << i }
      end

      to_place = []
      buffers.each do |nm, bs|
        if input_names[nm]
          first = 0
          last = use_idx[nm].empty? ? 0 : use_idx[nm].last
        elsif prod_idx[nm]
          first = prod_idx[nm]
          last = output_names[nm] ? [kernels.size - 1, 0].max : (use_idx[nm].empty? ? first : use_idx[nm].last)
        else
          next
        end
        to_place << { name: nm, nbytes: bs[:nbytes], first_kernel: first, last_kernel: last }
      end

      offsets, mem_size = plan_arena(to_place, 64)
      allocations = to_place.map do |t|
        aligned = ((t[:nbytes] + 63) / 64) * 64
        aligned = 64 if aligned < 1
        { name: t[:name], offset: offsets.fetch(t[:name]), nbytes: aligned,
          first_kernel: t[:first_kernel], last_kernel: t[:last_kernel] }
      end

      {
        schema_version: 1,
        inputs: inputs,
        outputs: outputs,
        kernels: kernels,
        dependencies: deps,
        allocations: allocations,
        memory_size: mem_size
      }
    end

    # Per-output-channel symmetric INT8 quantization (emitter.py: codes_of), offset by +128.
    def self.codes_of(weights, out_channels)
      raise Error, "codes_of: invalid out_channels" if out_channels <= 0 || (weights.size % out_channels) != 0
      inner = weights.size / out_channels
      out = Array.new(weights.size)
      out_channels.times do |c|
        base = c * inner
        peak = 0.0
        inner.times { |j| v = weights[base + j].abs; peak = v if v > peak }
        step = peak == 0.0 ? 1.0 : peak / 127.5
        inner.times do |j|
          q = (weights[base + j] / step).round(half: :even)
          q = -128 if q < -128
          q = 127 if q > 127
          out[base + j] = q + 128
        end
      end
      out
    end

    # pulsar2 llm_build INT8 quantization (emitter.py: llm_codes_of).
    def self.llm_codes_of(weights, rows, cols)
      raise Error, "llm_codes_of: invalid shape" if rows <= 0 || cols <= 0 || weights.size != rows * cols
      out = Array.new(weights.size)
      rows.times do |r|
        base = r * cols
        argmax = 0
        best = weights[base].abs
        (1...cols).each do |c|
          a = weights[base + c].abs
          if a > best
            best = a
            argmax = c
          end
        end
        scale = -weights[base + argmax] / 128.0
        cols.times do |c|
          q = (weights[base + c] / scale + 0.5).floor + 128
          q = 0 if q < 0
          q = 255 if q > 255
          out[base + c] = q
        end
      end
      out
    end

    # Single-input elementwise DMA tile words (dma_tile_predict.py).
    def self.relu_tile_words(nchw, elem_bytes = 4)
      raise Error, "relu_tile_words: only decoded for rank-4 NCHW tensors" unless nchw.size == 4
      n, c, h, w = nchw
      raise Error, "relu_tile_words: non-positive dim" if n <= 0 || c <= 0 || h <= 0 || w <= 0
      raise Error, "relu_tile_words: C=1 tensors fold a different axis; not decoded" if c == 1
      raise Error, "relu_tile_words: batch is not a power of two" if n > 1 && (n & (n - 1)) != 0
      return Array.new(10, 0) if n * c * h * w * elem_bytes <= 262_144

      length = n * c
      row = h * w
      entries = 4
      chunk = 0
      loop do
        chunk = (length + entries - 1) / entries
        break if chunk * row * elem_bytes <= 524_288 || entries >= length
        entries *= 2
      end
      raise Error, "relu_tile_words: N*C does not divide evenly by required entry count" unless (length % entries).zero?

      stride = chunk * row * elem_bytes
      offsets = cpython_set_order((0...entries).map { |k| k * stride })
      offsets * 10
    end

    # Two-input elementwise npu_params bytes (add_tile_predict.py, elementwise_two_input_tile_predict.py).
    def self.two_input_params(op, nchw, x_scale, z_scale, y_scale, elem_bytes = 4)
      is_add_sub = %w[Add Sub].include?(op)
      is_mul_div = %w[Mul Div].include?(op)
      raise Error, "two_input_params: unknown op #{op}" unless is_add_sub || is_mul_div
      raise Error, "two_input_params: only decoded for rank-4 NCHW tensors" unless nchw.size == 4
      raise Error, "two_input_params: N*C >= 2048 splits into undecoded read/write mix" if nchw[0] * nchw[1] >= 2048

      out = +""
      if is_add_sub
        qx = (x_scale.to_f / y_scale.to_f * 32_768.0).round(half: :even) & 0xFFFF
        qz = (z_scale.to_f / y_scale.to_f * 32_768.0).round(half: :even) & 0xFFFF
        out << [qx].pack("v")
        out << [qz].pack("v") if qx != qz
      end
      relu = relu_tile_words(nchw, elem_bytes)
      cycle = relu[0, relu.size / 10]
      15.times { out << cycle.pack("V*") }
      out.b
    end

    # TENG float32 register bytes for Relu / Sqrt (elementwise_scale_emit.py).
    def self.teng_floats(op, x_scale, y_scale = x_scale)
      raise Error, "teng_floats: x_scale must be positive finite" unless x_scale > 0 && x_scale.finite?
      case op
      when "Relu"
        [1.0 / x_scale, x_scale].pack("e2").b
      when "Sqrt"
        raise Error, "teng_floats: y_scale must be positive finite" unless y_scale > 0 && y_scale.finite?
        vals = [1.0 / x_scale, x_scale]
        vals << y_scale if x_scale != y_scale
        vals.pack("e*").b
      else
        raise Error, "teng_floats: unsupported op #{op}"
      end
    end

    # Tiled Transpose npu_params uint32 words (transpose_tiled_params.py).
    def self.transpose_tile_words(r, c, elem_bytes = 4)
      raise Error, "transpose_tile_words: non-positive dim" if r <= 0 || c <= 0 || elem_bytes <= 0
      return Array.new(10, 0) if elem_bytes * r * c <= 65_536

      if (c % 8) != 0
        raise Error, "transpose_tile_words: R-tiled plan requires 4-byte elements" unless elem_bytes == 4
        raise Error, "transpose_tile_words: R-tiled plan requires R % 8 == 0 and 8 < C <= 644" if (r % 8) != 0 || c <= 8 || c > 644
        tr = [8, ((r / 4) / 8) * 8].max
        raise Error, "transpose_tile_words: row tile too large" if tr * c > 15_680
        k = (r + tr - 1) / tr
        src = (0...k).map { |i| i * tr * 4 * c }
        dst = (0...k).map { |i| i * tr * 4 }
        return (cpython_set_order(src) + cpython_set_order(dst)) * 5
      end

      pad = 1
      pad <<= 1 while pad < elem_bytes
      tc = [8, ((c / 4) / 8) * 8].max
      k = 0
      m = 1
      if r * tc * pad <= 131_072
        k = (c + tc - 1) / tc
      else
        raise Error, "transpose_tile_words: multi-chunk plans require C power of two >= 32" if c < 32 || (c & (c - 1)) != 0
        found = false
        until found
          (1..3).each do |cand_m|
            rr = (r + cand_m - 1) / cand_m
            if rr * tc * pad <= 131_072
              k = c / tc
              m = cand_m
              found = true
              break
            end
          end
          unless found
            raise Error, "transpose_tile_words: more than three row chunks not decoded" if tc == 8
            tc /= 2
          end
        end
      end
      raise Error, "transpose_tile_words: row chunking only validated for 4-byte elements" if elem_bytes != 4 && m > 1

      rr = (r + m - 1) / m
      src = []
      dst = []
      k.times do |j|
        m.times { |i| src << (i * rr * elem_bytes * c + j * tc * elem_bytes) }
        dst << (j * tc * elem_bytes * r)
      end
      (cpython_set_order(src) + cpython_set_order(dst)) * 5
    end

    # Short-unit LZ77 decode (short_unit_codec.py: decode).
    def self.short_unit_decode(stream)
      s = stream.b
      out = +"".b
      i = 0
      n = s.bytesize
      while i < n
        t = s.getbyte(i)
        if t < 0x80
          j = i + 1 + t + 1
          raise Error, "short_unit_decode: literal run overruns stream" if j > n
          out << s.byteslice(i + 1, t + 1)
          i = j
          next
        end
        raise Error, "short_unit_decode: truncated back-reference" if i + 1 >= n
        length = (t & 0x1F) + 3
        off = (s.getbyte(i + 1) << 2) | ((t >> 5) & 3)
        i += 2
        if (t & 0x1F) == 0x1F
          raise Error, "short_unit_decode: missing length extension" if i >= n
          length += s.getbyte(i)
          i += 1
        end
        raise Error, "short_unit_decode: invalid offset" if off <= 0 || off > out.bytesize
        start = out.bytesize - off
        length.times { |k| out << out.getbyte(start + k) }
      end
      out
    end

    # Short-unit LZ77 encode within Pulsar2's native envelope (short_unit_codec.py: encode).
    def self.short_unit_encode(raw)
      r = raw.b
      n = r.bytesize
      out = +"".b
      lit = +"".b
      chains = Hash.new { |h, k| h[k] = [] }
      flush_lit = lambda do
        k = 0
        while k < lit.bytesize
          chunk = [128, lit.bytesize - k].min
          out << (chunk - 1)
          out << lit.byteslice(k, chunk)
          k += chunk
        end
        lit.clear
      end

      i = 0
      while i < n
        best_len = 0
        best_off = 0
        if i + 4 <= n
          chains[r.byteslice(i, 4)].reverse_each do |p|
            off = i - p
            next if off < 25
            break if off > 1023
            limit = [289, n - i, off].min
            len = 4
            len += 1 while len < limit && r.getbyte(p + len) == r.getbyte(i + len)
            best_len, best_off = len, off if len > best_len
          end
        end
        best_len = [best_len, n - 12 - i].min
        step = best_len >= 4 ? best_len : 1
        (i...(i + step)).each { |p| chains[r.byteslice(p, 4)] << p if p + 4 <= n }
        if step > 1
          flush_lit.call
          hi = (best_off & 3) << 5
          if best_len <= 33
            out << (0x80 | hi | (best_len - 3)) << (best_off >> 2)
          else
            out << (0x80 | hi | 0x1F) << (best_off >> 2) << (best_len - 34)
          end
        else
          lit << r.getbyte(i)
        end
        i += step
      end
      flush_lit.call
      out
    end

    # FlatBuffers MCode tail-table manifest parser & validator (mcode.py).
    def self.parse_tables_at(mc, vec)
      return nil if vec + 4 > mc.bytesize
      n = mc.byteslice(vec, 4).unpack1("V")
      return nil if n < 1 || n > 64 || vec + 4 + 4 * n > mc.bytesize
      tables = []
      n.times do |k|
        p = vec + 4 + 4 * k
        rel = mc.byteslice(p, 4).unpack1("V")
        tpos = p + rel
        return nil if tpos + 4 > mc.bytesize
        voff = mc.byteslice(tpos, 4).unpack1("l<")
        vt = tpos - voff
        return nil if vt < 0 || vt + 4 > mc.bytesize
        vsz, tsz = mc.byteslice(vt, 4).unpack("v2")
        return nil if vsz < 4 || vt + vsz > mc.bytesize || tpos + tsz > mc.bytesize
        fields = {}
        ((vsz - 4) / 2).times do |f|
          foff = mc.byteslice(vt + 4 + 2 * f, 2).unpack1("v")
          next if foff.zero?
          return nil if tpos + foff + 2 > mc.bytesize
          fields[f] = (foff + 4 <= tsz && tpos + foff + 4 <= mc.bytesize) ?
            mc.byteslice(tpos + foff, 4).unpack1("V") : mc.byteslice(tpos + foff, 2).unpack1("v")
        end
        tables << fields
      end
      tables
    end

    def self.find_tail_vector(mc)
      raise Error, "mcode_parse_manifest: blob too small" if mc.bytesize < 16
      idx = mc.index("\xA1\x00\x40\x02".b)
      first_verb = (idx && idx > 0) ? idx : [297, mc.bytesize].min
      valid_vec = lambda do |t|
        return false if t + 4 > mc.bytesize - 4
        n = mc.byteslice(t, 4).unpack1("V")
        return false if n < 1 || n > 64 || t + 4 + 4 * n > mc.bytesize
        offs = mc.byteslice(t + 4, 4 * n).unpack("V*")
        offs.all? { |x| x > 0 && x < 8192 } && offs == offs.sort
      end
      (0...(first_verb - 3)).step(4) do |o|
        t = o + mc.byteslice(o, 4).unpack1("V")
        return t if t > first_verb && t < mc.bytesize - 8 && valid_vec.call(t)
      end
      (0...(mc.bytesize - 64)).step(4) do |o|
        t = o + mc.byteslice(o, 4).unpack1("V")
        next unless t > 0 && t < mc.bytesize - 8 && valid_vec.call(t)
        tables = parse_tables_at(mc, t)
        next unless tables
        words = tables.sum { |tb| tb.fetch(2, 0) }
        pad = t % 8
        return t if (pad == 0 || pad == 4) && t >= pad + 8 * words
      end
      raise Error, "mcode_parse_manifest: no header word points at a tail table vector"
    end

    def self.mcode_parse_manifest(blob)
      mc = blob.b
      vec = find_tail_vector(mc)
      tables = parse_tables_at(mc, vec) or raise Error, "mcode_parse_manifest: invalid FlatBuffers tables"
      pad = vec % 8
      raise Error, "mcode_parse_manifest: tail vector not 4-byte aligned" unless pad == 0 || pad == 4
      raise Error, "mcode_parse_manifest: non-zero tail padding" unless mc.byteslice(vec - pad, pad) == ("\x00".b * pad)
      total_bytes = tables.sum { |tb| 8 * tb.fetch(2, 0) }
      raise Error, "mcode_parse_manifest: segment lengths exceed tail vector" if vec - pad < total_bytes
      header = vec - pad - total_bytes
      pos = header
      segs = tables.reverse.map do |tb|
        len = 8 * tb.fetch(2, 0)
        comp = tb.key?(5)
        s = { offset: pos, length: len, compressed: comp, compressed_len: comp ? tb[5] : 0 }
        pos += len
        s
      end
      { header_bytes: header, tail_vector: vec, tail_padding: pad, segments: segs }
    end

    def self.mcode_check_manifest(blob)
      mc = blob.b
      bad = []
      begin
        m = mcode_parse_manifest(mc)
      rescue Error => e
        return ["tail: #{e.message}"]
      end
      return ["segments: empty manifest"] if m[:segments].empty?
      end_off = m[:segments].last[:offset] + m[:segments].last[:length]
      bad << "segments: do not tile to tail vector" if end_off != m[:tail_vector] - m[:tail_padding]
      m[:segments].each_with_index do |seg, i|
        bad << "segment #{i}: length not multiple of 8" unless (seg[:length] % 8).zero?
        if seg[:offset] < m[:header_bytes] || seg[:offset] + seg[:length] > mc.bytesize
          bad << "segment #{i}: leaves blob"
          next
        end
        if seg[:compressed]
          if seg[:compressed_len] > seg[:length]
            bad << "segment #{i}: compressed_len exceeds segment length"
            next
          end
          if seg[:compressed_len] < 4 || mc.getbyte(seg[:offset]) >= 0x80 ||
             mc.byteslice(seg[:offset] + 1, 3) != "\xA7\x00\x00".b
            bad << "segment #{i}: missing compressed a7 00 00 header"
          end
          begin
            raw = short_unit_decode(mc.byteslice(seg[:offset], seg[:compressed_len]))
            bad << "segment #{i}: decompressed size not multiple of 8" unless (raw.bytesize % 8).zero?
          rescue Error => e
            bad << "segment #{i}: short_unit_decode failed: #{e.message}"
          end
        elsif seg[:length] >= 3 && mc.byteslice(seg[:offset], 3) != "\xA7\x00\x00".b
          bad << "segment #{i}: missing uncompressed a7 00 00 header"
        end
      end
      bad
    end

    # Mutable instruction-record builder (mcode_builder.py: MCodeProgram).
    class MCodeProgram
      VERBS6 = [0xA1, 0xA2, 0xA3, 0xA7, 0xA8, 0xA9].freeze

      def initialize
        @records = []
      end

      def record_count = @records.size

      def verb(verb, field, bank, operand)
        raise Error, "unsupported MCode verb" unless VERBS6.include?(verb)
        op = operand.pack("C*")
        raise Error, "verb operand must be 3 or 4 bytes" unless [3, 4].include?(op.bytesize)
        @records << ([verb, 0x00, field, bank].pack("C4") + op)
        self
      end

      def short_unit(prefix_width, payload, tag, reg, extra = [])
        raise Error, "width must be 0..4" unless (0..4).include?(prefix_width)
        raise Error, "payload length must equal width + 1" unless payload.size == prefix_width + 1
        raise Error, "tag 0x9f requires 1 extra byte" if tag == 0x9F && extra.size != 1
        raise Error, "only tag 0x9f supports extra byte" if tag != 0x9F && !extra.empty?
        @records << ([prefix_width, *payload, tag, reg, *extra].pack("C*"))
        self
      end

      def bare(tag, reg)
        @records << [tag, reg].pack("C2")
        self
      end

      def raw(byte)
        @records << [byte].pack("C")
        self
      end

      def encode = @records.join.b
    end

    # Conv requantisation tile layout & scaffold arithmetic (conv_scaffold_arithmetic.py).
    CONV_TILE_BYTE_BUDGET = 36_864

    def self.conv_tile_width(cin, k, cout, budget = CONV_TILE_BYTE_BUDGET)
      per_channel = cin * k * k
      [1, [cout, budget / per_channel].min].max
    end

    def self.conv_tile_offsets(cout, cin, k, budget = CONV_TILE_BYTE_BUDGET)
      per_channel = cin * k * k
      tw = conv_tile_width(cin, k, cout, budget)
      offsets = []
      pos = 0
      ch = 0
      while ch < cout
        w = [tw, cout - ch].min
        ws = pos
        bs = ws + per_channel * w
        ms = bs + 4 * w
        offsets << { channel: ch, width: w, weight_start: ws, bias_start: bs, m_start: ms }
        pos = ms + 4 * w
        ch += w
      end
      [offsets, pos]
    end

    def self.f32_round(x) = [x.to_f].pack("e").unpack1("e")

    def self.conv_scaffold_values(codes, x_scale, x_zero, y_scale, y_zero, w_scale, bias, out_channels)
      raise Error, "conv_scaffold_values: invalid out_channels" if out_channels <= 0 || (codes.size % out_channels) != 0
      inner = codes.size / out_channels
      bt = Array.new(out_channels)
      ms = Array.new(out_channels)
      out_channels.times do |c|
        q_sum = 0
        base = c * inner
        inner.times { |j| q_sum += codes[base + j] - 128 }
        ws = w_scale.is_a?(Array) ? w_scale[c] : w_scale
        b_val = bias.is_a?(Array) ? bias[c] : bias
        m = f32_round(x_scale.to_f * ws.to_f / y_scale.to_f)
        bt[c] = f32_round(y_zero.to_f - x_zero.to_f * q_sum * m + b_val.to_f / y_scale.to_f)
        ms[c] = m
      end
      [bt, ms]
    end

    # Bit-plane npu_params emitter (emitter.py: emit).
    # `bit_map` has `reference_table.bytesize * 8` entries: -1 = keep reference bit, >= 0 = source bit index.
    def self.emit_bit_planes(reference_table, bit_map, codes)
      ref = reference_table.b
      raise Error, "emit_bit_planes: bit_map length mismatch" unless bit_map.size == ref.bytesize * 8
      out = ref.bytes
      bit_map.each_with_index do |src_bit, dst_bit|
        next if src_bit < 0
        byte_i = dst_bit >> 3
        bit_i = dst_bit & 7
        src_val = (codes[src_bit >> 3] >> (src_bit & 7)) & 1
        out[byte_i] = (out[byte_i] & ~(1 << bit_i)) | (src_val << bit_i)
      end
      out.pack("C*")
    end

    # Binary elementwise TENG scale registers & generalized Q15 header (binary_op_scale_emit.py).
    BINARY_SCALE_REGS = (0x0F50...0x0FD0).step(0x10).to_a.freeze
    BINARY_DIVISOR_REGS = (0x0FD0...0x1050).step(0x10).to_a.freeze

    def self.f32_bits(x) = [f32_round(x)].pack("e").unpack1("V")

    def self.binary_op_values(op, x_scale, z_scale, y_scale)
      raise Error, "binary_op_values: unsupported op #{op}" unless %w[Add Sub Mul Div].include?(op)
      sx = f32_round(x_scale)
      sz = f32_round(z_scale)
      sy = f32_round(y_scale)
      [sx, sz, sy].each { |s| raise Error, "binary_op_values: scale must be positive finite" unless s > 0 && s.finite? }
      vals = [
        { name: "1/s_x", bits: f32_bits(1.0 / sx), regs: BINARY_SCALE_REGS },
        { name: "1/s_z", bits: f32_bits(1.0 / sz), regs: BINARY_SCALE_REGS }
      ]
      vals << { name: "s_y/(s_x*s_z)", bits: f32_bits(sy / (sx * sz)), regs: BINARY_DIVISOR_REGS } if op == "Mul"
      vals << { name: "s_x/(s_y*s_z)", bits: f32_bits(sx / (sy * sz)), regs: BINARY_DIVISOR_REGS } if op == "Div"
      vals << { name: "s_y", bits: f32_bits(sy), regs: BINARY_SCALE_REGS }
      vals
    end

    def self.binary_q15_header(op, x_scale, z_scale, y_scale)
      raise Error, "binary_q15_header: only Add/Sub carry a Q15 header" unless %w[Add Sub].include?(op)
      rx = f32_round(x_scale) / f32_round(y_scale)
      rz = f32_round(z_scale) / f32_round(y_scale)
      k = 0
      k += 1 while (rx * (2.0**-k) >= 1.0) || (rz * (2.0**-k) >= 1.0)
      shift_val = 15 - k
      scale = 2.0**shift_val
      qx = (rx * scale).round(half: :even) & 0xFFFF
      qz = (rz * scale).round(half: :even) & 0xFFFF
      hdr = (qx == qz ? [qx] : [qx, qz]).pack("v*")
      { bytes: hdr, shift_reg: shift_val }
    end

    # Live-operand MatMul scale roles & npu_params (matmul_record_emit.py).
    def self.matmul_scale_roles(sa, sb, sy)
      a = f32_round(sa)
      b = f32_round(sb)
      y = f32_round(sy)
      [a, b, y].each { |s| raise Error, "matmul_scale_roles: scale must be positive finite" unless s > 0 && s.finite? }
      {
        "1/s_A"       => f32_bits(1.0 / a),
        "1/s_B"       => f32_bits(1.0 / b),
        "s_Y"         => f32_bits(y),
        "s_A*s_B/s_Y" => f32_bits((a * b) / y),
        "1/s_Y"       => f32_bits(1.0 / y),
        "s_A/s_Y"     => f32_bits(a / y),
        "s_B/s_Y"     => f32_bits(b / y)
      }
    end

    def self.matmul_retarget_lane(template_bits, old_scales, new_scales)
      old_roles = matmul_scale_roles(*old_scales)
      new_roles = matmul_scale_roles(*new_scales)
      matches = old_roles.select { |_, bits| bits == template_bits }.keys
      raise Error, "matmul_retarget_lane: template bits 0x#{template_bits.to_s(16)} match no role" if matches.empty?
      targets = matches.map { |r| new_roles.fetch(r) }.uniq
      raise Error, "matmul_retarget_lane: ambiguous roles #{matches.join(", ")} disagree" if targets.size > 1
      targets[0]
    end

    def self.matmul_zero_point_ok?(old_zp, new_zp) = (old_zp.zero? == new_zp.zero?)

    def self.matmul_npu_params(n_cols, sa, sb, sy, zp_y)
      raise Error, "matmul_npu_params: n_cols must be positive" unless n_cols > 0
      padded = ((n_cols + 15) / 16) * 16
      m = f32_round(f32_round(sa) * f32_round(sb) / f32_round(sy))
      z = f32_round(zp_y)
      ((Array.new(n_cols, z) + Array.new(padded - n_cols, 0.0)) +
       (Array.new(n_cols, m) + Array.new(padded - n_cols, 0.0))).pack("e*").b
    end

    # Exact degree <= 2 polynomial fit over Rational (reshape_record_emit.py).
    # Returns [a0, a1, a2] (Rational) for y(x) = a0 + a1*x + a2*x^2, verified against all points.
    def self.fit_poly_rational(xs, ys)
      raise Error, "fit_poly_rational: need >= 4 points for degree <= 2 with slack" if xs.size != ys.size || xs.size < 4
      rx = xs.map { |x| Rational(x) }
      ry = ys.map { |y| Rational(y) }
      # Fit through first 3 distinct points via Lagrange interpolation, then verify all points.
      x0, x1, x2 = rx[0], rx[1], rx[2]
      y0, y1, y2 = ry[0], ry[1], ry[2]
      d0 = (x0 - x1) * (x0 - x2)
      d1 = (x1 - x0) * (x1 - x2)
      d2 = (x2 - x0) * (x2 - x1)
      raise Error, "fit_poly_rational: duplicate x" if d0.zero? || d1.zero? || d2.zero?

      a2 = y0 / d0 + y1 / d1 + y2 / d2
      a1 = -y0 * (x1 + x2) / d0 - y1 * (x0 + x2) / d1 - y2 * (x0 + x1) / d2
      a0 = y0 * (x1 * x2) / d0 + y1 * (x0 * x2) / d1 + y2 * (x0 * x1) / d2
      coeffs = [a0, a1, a2]

      rx.each_with_index do |x, i|
        val = eval_poly_rational(coeffs, x)
        raise Error, "fit_poly_rational: degree > 2 at index #{i}" unless val == ry[i]
      end
      coeffs
    end

    def self.eval_poly_rational(coeffs, x)
      rx = Rational(x)
      coeffs[0] + coeffs[1] * rx + coeffs[2] * rx * rx
    end

    # Misc op scale formulas, Log 258-entry LUT, and ReduceSum zp elision (misc_op_record_emit.py).
    def self.misc_op_scale_roles(op, sx, sy, reduce_n = 1)
      fsx = f32_round(sx)
      fsy = f32_round(sy)
      raise Error, "misc_op_scale_roles: scales must be positive finite" unless fsx > 0 && fsx.finite? && fsy > 0 && fsy.finite?
      case op
      when "ReduceSum"
        { "1/s_x" => f32_bits(1.0 / fsx), "s_x/s_y" => f32_bits(fsx / fsy), "s_y" => f32_bits(fsy) }
      when "ReduceMean"
        raise Error, "misc_op_scale_roles: reduce_n must be positive" unless reduce_n > 0
        { "1/s_x" => f32_bits(1.0 / fsx), "s_x/(s_y*N)" => f32_bits(fsx / (fsy * reduce_n.to_f)), "s_y" => f32_bits(fsy) }
      when "Softmax"
        { "1/s_x" => f32_bits(1.0 / fsx), "s_x" => f32_bits(fsx), "1/s_y" => f32_bits(1.0 / fsy), "s_y" => f32_bits(fsy) }
      when "MaxPool", "Neg"
        { "1/s_x" => f32_bits(1.0 / fsx), "s_x" => f32_bits(fsx) }
      when "Log"
        { "1/s_x" => f32_bits(1.0 / fsx), "s_y" => f32_bits(fsy) }
      else
        raise Error, "misc_op_scale_roles: unsupported op #{op}"
      end
    end

    def self.neg_zp_y(zpx) = 255 - zpx

    def self.log_lut_entries(sx, zpx, sy, zpy)
      fsx = f32_round(sx)
      fsy = f32_round(sy)
      entries = (0..255).map do |q|
        x = (q - zpx) * fsx
        if x <= 0.0
          0
        else
          v = (Math.log(x) / fsy).round(half: :even) + zpy
          v < 0 ? 0 : (v > 255 ? 255 : v)
        end
      end
      entries << entries[255] << 0
      entries
    end

    # Emits ReduceSum's 3-stage (0x1a90, 0x1b10) register writes with Pulsar2's 0x1b10 elision rule.
    def self.reducesum_zp_stage_writes(zpx, zpy, shift_pow2)
      raise Error, "reducesum_zp_stage_writes: zp_x == 0 not supported" if zpx.zero?
      stages = [
        [0, zpx],
        [zpx * shift_pow2, zpy],
        [zpy, 0]
      ]
      cur_1b10 = nil
      writes = []
      stages.each do |a90, b10|
        writes << [0x1A90, a90]
        if cur_1b10 != b10
          writes << [0x1B10, b10]
          cur_1b10 = b10
        end
      end
      writes
    end

    # Memory-only op npu_params packers (memory_emit.py: Slice, Gather).
    def self.slice_npu_params(start, elem_bytes = 4)
      raise Error, "slice_npu_params: negative start" if start < 0 || elem_bytes <= 0
      Array.new(5, start * elem_bytes).pack("Q<5").b
    end

    def self.gather_npu_params(indices)
      indices.pack("V*").b
    end

    # Relays out one compressed segment in an MCode blob (step_recalibrate.py: relayout).
    def self.mcode_relayout_segment(blob, index, stream)
      mc = blob.b
      st = stream.b
      man = mcode_parse_manifest(mc)
      segs = man[:segments]
      raise Error, "mcode_relayout_segment: index #{index} out of range" if index < 0 || index >= segs.size
      seg = segs[index]
      raise Error, "mcode_relayout_segment: segment #{index} is not compressed" unless seg[:compressed]

      old_room = seg[:length]
      new_room = ((st.bytesize + 31) / 32) * 32
      delta = new_room - old_room
      boundary = seg[:offset] + old_room
      s0 = segs[0][:offset]

      out = (mc.byteslice(0, seg[:offset]) + st + ("\x00".b * (new_room - st.bytesize)) +
             mc.byteslice(boundary, mc.bytesize - boundary)).b

      vec = man[:tail_vector]
      n = segs.size
      put_field = lambda do |table_idx, field, val|
        p = vec + 4 + 4 * table_idx
        tpos = p + mc.byteslice(p, 4).unpack1("V")
        voff = mc.byteslice(tpos, 4).unpack1("l<")
        vt = tpos - voff
        _vsz, tsz = mc.byteslice(vt, 4).unpack("v2")
        foff = mc.byteslice(vt + 4 + 2 * field, 2).unpack1("v")
        raise Error, "mcode_relayout_segment: field #{field} missing in tail table" if foff.zero?
        width = (foff + 4 <= tsz) ? 4 : 2
        at = tpos + foff + delta
        out[at, width] = [val].pack(width == 4 ? "V" : "v")
      end

      if delta.zero?
        put_field.call(n - 1 - index, 5, st.bytesize)
        return out
      end

      (0...(s0 - 3)).step(4) do |o|
        u = mc.byteslice(o, 4).unpack1("V")
        out[o, 4] = [u + delta].pack("V") if o + u >= boundary && o + u <= mc.bytesize
      end

      if s0 >= 4 && mc.byteslice(s0 - 4, 4).unpack1("V") * 8 == segs.sum { |s| s[:length] }
        words = mc.byteslice(s0 - 4, 4).unpack1("V")
        out[s0 - 4, 4] = [words + delta / 8].pack("V")
      end

      put_field.call(n - 1 - index, 2, new_room / 8)
      put_field.call(n - 1 - index, 5, st.bytesize)
      out
    end

    # Builds AX650 `neu mode` `npu_graph_info` JSON & compose segment manifest from ScheduleIR
    # (compose_emit.py / template_model_generator.py).
    def self.build_npu_graph_info(sched, mcode_bytes:, npu_params_bytes:)
      tensor_entry = lambda do |buf, offset|
        {
          name: buf[:name],
          shape: buf[:shape],
          elem_type: buf[:elem_type],
          nbytes: buf[:nbytes],
          offset: offset
        }
      end
      alloc_map = {}
      sched[:allocations].each { |a| alloc_map[a[:name]] = a[:offset] }
      {
        schema_version: 1,
        inputs: sched[:inputs].map { |b| tensor_entry.call(b, alloc_map.fetch(b[:name])) },
        outputs: sched[:outputs].map { |b| tensor_entry.call(b, alloc_map.fetch(b[:name])) },
        memory_size: sched[:memory_size],
        mcode_size: mcode_bytes,
        npu_params_size: npu_params_bytes,
        segments: sched[:kernels].each_with_index.map do |k, idx|
          { segment: idx, kernel: k[:name], chain: k[:chain], inputs: k[:inputs], output: k[:output] }
        end
      }
    end

    # Measured composed Gather chains from compose_emit.py.
    COMPOSE_CHAINS = {
      "gather_reshape" => { inputs: %w[x], output_shape: [1, 1, 8, 4] },
      "gather_reshape_matmul" => { inputs: %w[x w], output_shape: [1, 1, 8, 6] },
      "gather_reshape_matmul_transpose" => { inputs: %w[x w], output_shape: [1, 1, 6, 8] },
      "gather_reshape_matmul_transpose_add" => { inputs: %w[x w b], output_shape: [1, 1, 6, 8] }
    }.freeze

    # Retargets the 8 Gather index words in a composed chain's npu_params table
    # (compose_emit.py), validating table size, zero-padding positions, and MCode layout.
    def self.retarget_compose_gather_params(chain, template_words, reference_words, indices,
                                            mcode_len: nil, template_mcode_len: nil,
                                            seg_layout: nil, template_seg_layout: nil)
      raise Error, "unmeasured chain #{chain.inspect}" unless COMPOSE_CHAINS.key?(chain)
      unless indices.is_a?(Array) && indices.size == 8 && indices.all? { |v| v.is_a?(Integer) && v >= 0 && v < 16 }
        raise Error, "indices must be 8 integers in [0, 15]"
      end
      raise Error, "reference npu_params size does not match template" unless reference_words.size == template_words.size
      raise Error, "reference Gather index out of bounds" if reference_words[0, 8].any? { |v| v >= 16 }

      (8...template_words.size).each do |i|
        raise Error, "reference npu_params padding must be zero at word #{i}" if template_words[i].zero? && !reference_words[i].zero?
      end
      if mcode_len && template_mcode_len && mcode_len != template_mcode_len
        raise Error, "reference MCode size does not match template"
      end
      if seg_layout && template_seg_layout && seg_layout != template_seg_layout
        raise Error, "reference MCode segment layout does not match template"
      end

      (indices + reference_words[8..]).pack("V*")
    end

    # Value-independent structural signature and template-reuse check (template_model_generator.py).
    def self.validate_template_topology(source_sig, template_source_sig, template_io, template_nodes)
      raise Error, "source graph does not match validated AX template topology" unless source_sig == template_source_sig
      template_src_io = [template_source_sig[:inputs].sort, template_source_sig[:outputs].sort]
      raise Error, "compiled AX template IO does not match source graph" unless template_io == template_src_io
      unless template_nodes.size == 1 && template_nodes[0] == "neu mode"
        raise Error, "template must contain exactly one fused neu mode node"
      end
      true
    end

    # Retargets ScheduleIR buffer names by positional IO mapping (graph_generator.py).
    def self.retarget_schedule_names(schedule, model_inputs, source_inputs, model_outputs, source_outputs)
      return schedule if model_inputs.size != source_inputs.size || model_outputs.size != source_outputs.size

      rename = {}
      source_inputs.zip(model_inputs).each { |old_n, new_n| rename[new_n] = old_n if old_n != new_n }
      source_outputs.zip(model_outputs).each { |old_n, new_n| rename[new_n] = old_n if old_n != new_n }

      replace = lambda do |val|
        case val
        when String then rename.fetch(val, val)
        when Array then val.map { |v| replace.call(v) }
        when Hash then val.transform_values { |v| replace.call(v) }
        else val
        end
      end

      out = replace.call(schedule)
      out[:inputs].zip(model_inputs).each { |entry, name| entry[:name] = name } if out[:inputs]
      out[:outputs].zip(model_outputs).each { |entry, name| entry[:name] = name } if out[:outputs]
      out
    end
  end
end

require_relative "axera/mcode_codec"
require_relative "axera/tiny_emit"
require_relative "axera/fields"
