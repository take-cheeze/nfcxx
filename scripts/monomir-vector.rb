# Unroll the inlined slice::Iter<u64> sum. Keep the scalar loop for
# short slices and the tail. The borrow checker sees the original MIR.
module MonomirVector
  module_function

  ITER = "ZRG3cE9core0_0_05slice4iter4Iter1gCg"
  NN = "ZRG3cE9core0_0_03ptr8non_null7NonNull1gCg"
  # The iterator constructor can be arbitrary. Match next() exactly.
  STEP = MonomirLoops::BYTE_ITER.except(:start, :DATA, :END, :INIT)
                                .transform_values { |s| s.gsub("u8", "u64") }.freeze
  WIDTH = 8

  def unroll(blocks, locals)
    types = locals.to_h
    return unless types.value?(ITER)

    blocks.to_a.each do |header, text|
      next unless text.include?(" = &mut ")
      v = MonomirLoops.match_iter(blocks, STEP, {HEAD: header, NN: NN})
      next unless v && types[v[:iter]] == ITER && blocks[v[:PANIC]] == "\t\tDIVERGE"
      body = blocks[v[:BODY]]
      next unless body
      sum = body.match(/\A\t\tASSIGN (var\d+) = =\(\*#{v[:payload]}\);\n\t\tASSIGN (var\d+) = BINOP \2 \+ \1;\n\t\tGOTO #{header}\z/)
      next unless sum && types[sum[2]] == "u64" && types[sum[1]] == "u64"
      next unless private_step?(blocks, v, sum[1], sum[2])

      return emit_chunk(blocks, locals, v, sum[2])
    end
  end

  # Each visit to the test must have obtained both pointers from this
  # iterator. Reject alternate entries and externally visible temporaries.
  def private_step?(blocks, v, item, sum)
    temps = v.values.grep(/\Avar\d+\z/) + [item, sum]
    return false unless temps.uniq == temps
    temps -= [v[:iter], sum]
    step = STEP.keys.map { |label| v[label] } + [v[:BODY]]
    return false if step.uniq != step || step.include?("0")
    edges = MonomirScalarize.successors_for(blocks)
    return false if edges.empty?
    blocks.each do |id, text|
      next if step.include?(id)
      # scalarize_enums leaves an unreachable switch on the old tag.
      if text.start_with?("\t\tIF #{v[:present]} goto ") && id != "0"
        next if edges.values.none? { |succ| succ.include?(id) }
      end
      return false unless (edges[id] & (step - [v[:HEAD]])).empty?
      if id == v[:EXIT]
        return false unless text.match?(/\A\t\tASSIGN #{v[:present]} = false;\n\t\tDROP #{v[:receiver]};\n\t\tGOTO \d+\z/)
      elsif !(text.scan(/\bvar\d+\b/) & temps).empty?
        return false
      end
    end
    true
  end

  def emit_chunk(blocks, locals, v, sum)
    first = blocks.keys.map(&:to_i).max + 1
    next_var = locals.map { |n, _| n[3..].to_i }.max + 1
    cur, limit, bytes, more, ptr, val = ["usize", "usize", "usize", "bool", "*mut u64", "u64"].map do |ty|
      name = "var#{next_var}"
      next_var += 1
      locals << [name, ty]
      name
    end

    # Compare byte addresses before forming any new pointer. In a valid
    # slice the end is never below the current element.
    extra = {first.to_s => blocks.fetch(v[:TEST])}
    blocks[v[:TEST]] = [
      "ASSIGN #{cur} = CAST #{v[:here]} as usize;",
      "ASSIGN #{limit} = CAST #{v[:there]} as usize;",
      "ASSIGN #{bytes} = BINOP #{limit} - #{cur};",
      "ASSIGN #{more} = BINOP #{bytes} >= #{WIDTH * 8} usize;",
      "IF #{more} goto #{first + 1} else #{first}"
    ].map { |s| "\t\t#{s}" }.join("\n")

    # Preserve addition order and calculate each offset from the same base.
    WIDTH.times do |i|
      src = i.zero? ? v[:here] : ptr
      extra[(first + 1 + i).to_s] = [
        "ASSIGN #{val} = =(*#{src});",
        "ASSIGN #{sum} = BINOP #{sum} + #{val};",
        "CALL #{ptr} = \"offset\"<*mut u64,usize,>(#{v[:here]}, #{i + 1} usize, ) goto #{first + i + 2} else #{v[:PANIC]}"
      ].map { |s| "\t\t#{s}" }.join("\n")
    end
    extra[(first + 1 + WIDTH).to_s] = [
      "ASSIGN #{v[:newptr]} = CAST #{ptr} as *const u64;",
      "ASSIGN (*#{v[:receiver]}).0 = { #{v[:newptr]}, }: #{NN};",
      "DROP #{v[:receiver]};",
      "GOTO #{v[:HEAD]}"
    ].map { |s| "\t\t#{s}" }.join("\n")
    blocks.merge!(extra)
  end
end
