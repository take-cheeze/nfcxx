# frozen_string_literal: true

# Untiled Transpose field fitting (onnx-simplifier scripts/axera/transpose_fields.py) and the ReduceSum
# npu_params main offset block (reducesum_decode.py).
module UopGen
  module Axera
    TRANSPOSE_NOISE = (301...326).freeze

    def self.ceil8(c) = (c + 7) / 8

    # Quantity name -> value for an (R, C) shape, in fitting priority order.
    TRANSPOSE_FEATURES = {
      "4RC-1" => ->(r, c) { 4 * r * c - 1 }, "4RC" => ->(r, c) { 4 * r * c },
      "4C-1" => ->(_r, c) { 4 * c - 1 }, "4C" => ->(_r, c) { 4 * c },
      "32q" => ->(_r, c) { 32 * ceil8(c) }, "4q" => ->(_r, c) { 4 * ceil8(c) },
      "2q" => ->(_r, c) { 2 * ceil8(c) }, "2q-2" => ->(_r, c) { 2 * ceil8(c) - 2 },
      "q-1" => ->(_r, c) { ceil8(c) - 1 }, "q" => ->(_r, c) { ceil8(c) },
      "Rq-1" => ->(r, c) { r * ceil8(c) - 1 }, "Rq" => ->(r, c) { r * ceil8(c) },
      "R-1" => ->(r, _c) { r - 1 }, "R" => ->(r, _c) { r },
      "C-1" => ->(_r, c) { c - 1 }, "C" => ->(_r, c) { c },
      "4R-1" => ->(r, _c) { 4 * r - 1 }, "4R" => ->(r, _c) { 4 * r }
    }.freeze

    def self.feature_byte(value, index) = (value >> (8 * index)) & 0xFF

    # builds: {[R, C] => blob}. Returns {position => [feature, byte index]} in transpose_fields.fit's order.
    def self.transpose_fit(builds, carries: true, tie_break: false)
      shapes = builds.keys.sort
      length = builds[shapes[0]].bytesize
      raise Error, "training builds differ in length; not one form class" if builds.values.any? { |b| b.bytesize != length }
      fields = {}
      length.times do |pos|
        next if TRANSPOSE_NOISE.cover?(pos)
        values = shapes.map { |s| builds[s].getbyte(pos) }
        next if values.uniq.size == 1
        matches = TRANSPOSE_FEATURES.flat_map do |name, fn|
          (0...3).select { |idx| shapes.all? { |s| feature_byte(fn.call(*s), idx) == builds[s].getbyte(pos) } }.map { |idx| [name, idx] }
        end
        raise Error, "position #{pos} matches no feature: #{values}" if matches.empty?
        raise Error, "position #{pos} is ambiguous: #{matches}" if matches.size > 1 && !tie_break
        fields[pos] = matches[0]
      end
      if carries
        fields.to_a.each do |pos, (name, idx)|
          nxt = pos + 1
          next if idx != 0 || fields.key?(nxt) || TRANSPOSE_NOISE.cover?(nxt)
          fn = TRANSPOSE_FEATURES[name]
          fields[nxt] = [name, 1] if shapes.all? { |s| feature_byte(fn.call(*s), 1) == builds[s].getbyte(nxt) }
        end
      end
      fields
    end

    def self.transpose_predict(template, fields, shape)
      out = template.b.dup
      fields.each { |pos, (name, idx)| out.setbyte(pos, feature_byte(TRANSPOSE_FEATURES.fetch(name).call(*shape), idx)) }
      out
    end

    def self.transpose_mismatches(predicted, actual)
      return [-1] if predicted.bytesize != actual.bytesize
      (0...actual.bytesize).select { |i| predicted.getbyte(i) != actual.getbyte(i) && !TRANSPOSE_NOISE.cover?(i) }
    end

    # [byte-exact count, [[shape, mismatching positions], ...]] over held_out sorted by shape.
    def self.transpose_score(template, fields, held_out)
      exact = 0
      bad = []
      held_out.keys.sort.each do |shape|
        diff = transpose_mismatches(transpose_predict(template, fields, shape), held_out[shape])
        diff.empty? ? exact += 1 : bad << [shape, diff]
      end
      [exact, bad]
    end

    # ReduceSum (single axis) npu_params main offset block, in CPython set order (reducesum_decode.py).
    def self.reducesum_main_offsets(n, row, elem_bytes = 4, budget = 524_288)
      entries = 4
      chunk = nil
      loop do
        chunk = -(-n / entries)
        break if chunk * row * elem_bytes <= budget || entries >= n
        entries *= 2
      end
      stride = chunk * row * elem_bytes
      cpython_set_order((0...entries).map { |k| k * stride })
    end
  end
end
