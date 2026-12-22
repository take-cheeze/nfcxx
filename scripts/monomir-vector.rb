# Batch range pushes and slice sums over u64. Keep scalar paths for growth
# and short tails. The borrow checker sees the original MIR.
module MonomirVector
  module_function

  ITER = "ZRG3cE9core0_0_05slice4iter4Iter1gCg"
  NN = "ZRG3cE9core0_0_03ptr8non_null7NonNull1gCg"
  # The iterator constructor can be arbitrary. Match next() exactly.
  STEP = MonomirLoops::BYTE_ITER.except(:start, :DATA, :END, :INIT)
                                .transform_values { |s| s.gsub("u8", "u64") }.freeze
  WIDTH = 32

  def unroll(blocks, locals, params = [])
    types = locals.to_h
    masked_sum(blocks, locals, types, params) if ENV["MRUSTC_MONOMIR_VECTORIZE"] == "1" && types.any? { |_, v| v == WORD_ITER }
    return unless types.any? { |_, v| v == ITER }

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
  def private_step?(blocks, v, item, sum, *extra)
    temps = v.values.grep(/\Avar\d+\z/) + [item, sum] + extra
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

  # A masked u32 reduction can use packed 32-bit addition until the
  # maximum possible subtotal would overflow. Widen once per full chunk.
  WORD_ITER = "ZRG3cE9core0_0_05slice4iter4Iter1gCe"
  WORD_NN = "ZRG3cE9core0_0_03ptr8non_null7NonNull1gCe"
  WORD_STEP = STEP.transform_values { |s| s.gsub("u64", "u32") }.freeze
  WORD_COUNT = 256

  def masked_sum(blocks, locals, types, params)
    blocks.to_a.each do |header, text|
      next unless text.include?(" = &mut ")
      v = MonomirLoops.match_iter(blocks, WORD_STEP, {HEAD: header, NN: WORD_NN})
      next unless v && types[v[:iter]] == WORD_ITER && blocks[v[:PANIC]] == "\t\tDIVERGE"
      body = blocks[v[:BODY]]
      next unless body
      # Match a pure bitwise map with a loop-invariant operand. Keep
      # the original iterator body intact for the final short chunk.
      match = body.match(/\A
        \t\tASSIGN\ (var\d+)\ =\ =\(\*#{v[:payload]}\);\n
        \t\tASSIGN\ (var\d+)\ =\ CAST\ ((?:var|arg)\d+)\ as\ u32;\n
        \t\tASSIGN\ (var\d+)\ =\ BINOP\ \1\ ([\^|&])\ \2;\n
        \t\tASSIGN\ (var\d+)\ =\ BINOP\ \4\ &\ (\d+)\ u32;\n
        \t\tASSIGN\ (var\d+)\ =\ CAST\ \6\ as\ u64;\n
        \t\tASSIGN\ (var\d+)\ =\ BINOP\ \9\ \+\ \8;\n
        \t\tGOTO\ #{header}\z/x)
      next unless match
      item, key, source, mapped, op, masked, mask, wide, sum = match.captures
      next unless mask.to_i * WORD_COUNT < (1 << 32)
      next unless [item, key, mapped, masked].all? { |name| types[name] == "u32" }
      source_type = source.start_with?("arg") ? params[source[3..].to_i] : types[source]
      next unless types[wide] == "u64" && types[sum] == "u64" && %w[u32 usize u64].include?(source_type)
      next if v.any? { |_, val| val == source } || [item, key, mapped, masked, wide, sum].include?(source)
      next unless private_step?(blocks, v, item, sum, key, mapped, masked, wide)

      first = blocks.keys.map(&:to_i).max + 1
      next_var = locals.map { |n, _| n[3..].to_i }.max + 1
      base, limit, bytes, cond, idx, pos, ptr, subtotal = ["usize", "usize", "usize", "bool", "i32", "usize", "*mut u32", "u32"].map do |ty|
        name = "var#{next_var}"
        next_var += 1
        locals << [name, ty]
        name
      end
      blocks[first.to_s] = blocks.fetch(v[:TEST])
      emit = lambda do |id, lines|
        blocks[id.to_s] = lines.map { |s| "\t\t#{s}" }.join("\n")
      end
      emit.call(v[:TEST], [
        "ASSIGN #{base} = CAST #{v[:here]} as usize;",
        "ASSIGN #{limit} = CAST #{v[:there]} as usize;",
        "ASSIGN #{bytes} = BINOP #{limit} - #{base};",
        "ASSIGN #{cond} = BINOP #{bytes} >= #{4 * WORD_COUNT} usize;",
        "IF #{cond} goto #{first + 1} else #{first}"
      ])
      emit.call(first + 1, [
        "ASSIGN #{key} = CAST #{source} as u32;",
        "ASSIGN #{idx} = 0 i32;",
        "ASSIGN #{subtotal} = 0 u32;",
        "GOTO #{first + 2}"
      ])
      emit.call(first + 2, [
        "ASSIGN #{cond} = BINOP #{idx} < #{WORD_COUNT} i32;",
        "IF #{cond} goto #{first + 3} else #{first + 5}"
      ])
      emit.call(first + 3, [
        "ASSIGN #{pos} = CAST #{idx} as usize;",
        "CALL #{ptr} = \"offset\"<*mut u32,usize,>(#{v[:here]}, #{pos}, ) goto #{first + 4} else #{v[:PANIC]}"
      ])
      emit.call(first + 4, [
        "ASSIGN #{item} = =(*#{ptr});",
        "ASSIGN #{mapped} = BINOP #{item} #{op} #{key};",
        "ASSIGN #{masked} = BINOP #{mapped} & #{mask} u32;",
        "ASSIGN #{subtotal} = BINOP #{subtotal} + #{masked};",
        "ASSIGN #{idx} = BINOP #{idx} + 1 i32;",
        "GOTO #{first + 2}"
      ])
      emit.call(first + 5, [
        "ASSIGN #{wide} = CAST #{subtotal} as u64;",
        "ASSIGN #{sum} = BINOP #{sum} + #{wide};",
        "CALL #{ptr} = \"offset\"<*mut u32,usize,>(#{v[:here]}, #{WORD_COUNT} usize, ) goto #{first + 6} else #{v[:PANIC]}"
      ])
      emit.call(first + 6, [
        "ASSIGN #{v[:newptr]} = CAST #{ptr} as *const u32;",
        "ASSIGN (*#{v[:receiver]}).0 = { #{v[:newptr]}, }: #{WORD_NN};",
        "DROP #{v[:receiver]};",
        "GOTO #{header}"
      ])
      return
    end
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

  # Inlined Range<u64> iteration and Vec<u64>::push after scalarization.
  # Match the entire loop, including grow_one and the allocation layout.
  VEC = "ZRG2cF10alloc0_0_03vec3Vec2gCgG2c_A5alloc6Global0g"
  PUSH = {
    HEAD: <<~MIR,
      ASSIGN $current = =$next;
      ASSIGN $limit = =$end;
      ASSIGN $more = BINOP $current < $limit;
      IF $more goto $INC else $EXIT
    MIR
    INC: <<~MIR,
      ASSIGN $value = =$next;
      CALL $next = "unchecked_add"<u64,>($value, 1 u64, ) goto $SOME else $PANIC
    MIR
    SOME: <<~MIR,
      ASSIGN $payload = =$value;
      ASSIGN $present = true;
      GOTO $PUSH
    MIR
    PUSH: <<~MIR,
      ASSIGN $borrow = &mut $vec;
      ASSIGN $item = =$payload;
      ASSIGN $len = =(*$borrow).1;
      ASSIGN $size = =$len;
      CALL $cap = "transmute"<ZRG3cE9core0_0_03num11niche_types14UsizeNoHighBit0g,usize,>((*$borrow).0 .0 .1, ) goto $TEST else $PANIC
    MIR
    TEST: <<~MIR,
      ASSIGN $full = BINOP $size == $cap;
      IF $full goto $GROW else $DATA
    MIR
    GROW: <<~MIR,
      ASSIGN $raw = &mut (*$borrow).0 .0;
      ASSIGN $tag = ENUM ZRG3cE9core0_0_03ptr9alignment13AlignmentEnum0g 3 { };
      ASSIGN $align = { $tag, }: ZRG3cE9core0_0_03ptr9alignment9Alignment0g;
      ASSIGN $layout = { 8 usize, $align, }: ZRG3cE9core0_0_05alloc6layout6Layout0g;
      CALL $result = ZRIG2cF10alloc0_0_07raw_vec11RawVecInner1gG2c_A5alloc6Global0g8grow_one0g($raw, $layout, ) goto $DATA else $PANIC
    MIR
    DATA: <<~MIR,
      ASSIGN $unique = =(*$borrow).0 .0 .0;
      CALL $bytes = "transmute"<ZRG3cE9core0_0_03ptr8non_null7NonNull1gCa,*mut u8,>($unique.0, ) goto $CAST else $PANIC
    MIR
    CAST: <<~MIR,
      ASSIGN $ptr = CAST $bytes as *mut u64;
      ASSIGN $shared = CAST $ptr as *const u64;
      ASSIGN $nonnull = { $shared, }: ZRG3cE9core0_0_03ptr8non_null7NonNull1gCg;
      CALL $base = "transmute"<ZRG3cE9core0_0_03ptr8non_null7NonNull1gCg,*mut u64,>($nonnull, ) goto $OFFSET else $PANIC
    MIR
    OFFSET: <<~MIR,
      CALL $dst = "offset"<*mut u64,usize,>($base, $len, ) goto $STORE else $PANIC
    MIR
    STORE: <<~MIR,
      ASSIGN (*$dst) = =$item;
      ASSIGN (*$borrow).1 = BINOP $len + 1 usize;
      DROP $borrow;
      GOTO $HEAD
    MIR
  }.freeze

  def batch_push(blocks, locals)
    types = locals.to_h
    return unless types.any? { |_, v| v == VEC }
    blocks.to_a.each do |id, text|
      next unless text.include?(" < ")
      v = MonomirLoops.match_iter(blocks, PUSH, {HEAD: id})
      next unless v && types[v[:vec]] == VEC && blocks[v[:PANIC]] == "\t\tDIVERGE"
      next unless [:next, :end, :item].all? { |k| types[v[k]] == "u64" }
      step = PUSH.keys.map { |k| v[k] }
      next unless step.uniq == step && !step.include?("0") && !step.include?(v[:EXIT])
      vars = v.values.grep(/\Avar\d+\z/)
      next unless vars.uniq == vars
      temps = vars - [v[:vec], v[:next], v[:end], v[:present]]
      edges = MonomirScalarize.successors_for(blocks)
      next if edges.empty?
      # Ignore the orphaned Option switch left by scalarize_enums.
      live = MonomirScalarize.reachable(edges, "0")
      next unless blocks.all? do |n, block|
        next true if step.include?(n)
        next false unless (block.scan(/\bvar\d+\b/) & temps).empty?
        (n != "0" && !live.include?(n)) || (edges[n] & (step - [id])).empty?
      end
      return emit_push(blocks, locals, v)
    end
  end

  def emit_push(blocks, locals, v)
    first = blocks.keys.map(&:to_i).max + 1
    fresh = locals.map { |n, _| n[3..].to_i }.max + 1
    space, left, fits, enough, ptr = ["usize", "u64", "bool", "bool", "*mut u64"].map do |ty|
      name = "var#{fresh}"
      fresh += 1
      locals << [name, ty]
      name
    end
    # The first push has already checked the range and grown if needed.
    # Use the pre-growth capacity so the growth iteration stays scalar.
    extra = {first.to_s => blocks.fetch(v[:STORE])}
    blocks[v[:STORE]] = [
      "ASSIGN #{space} = BINOP #{v[:cap]} - #{v[:len]};",
      "ASSIGN #{fits} = BINOP #{space} >= #{WIDTH} usize;",
      "ASSIGN #{left} = BINOP #{v[:end]} - #{v[:item]};",
      "ASSIGN #{enough} = BINOP #{left} >= #{WIDTH} u64;",
      "IF #{fits} goto #{first + 1} else #{first}"
    ].map { |s| "\t\t#{s}" }.join("\n")
    extra[(first + 1).to_s] = "\t\tIF #{enough} goto #{first + 2} else #{first}"
    WIDTH.times do |i|
      addr = i.zero? ? v[:dst] : ptr
      lines = ["ASSIGN (*#{addr}) = =#{v[:item]};"]
      if i + 1 < WIDTH
        lines << "ASSIGN #{v[:item]} = BINOP #{v[:item]} + 1 u64;"
        lines << "CALL #{ptr} = \"offset\"<*mut u64,usize,>(#{v[:dst]}, #{i + 1} usize, ) goto #{first + i + 3} else #{v[:PANIC]}"
      else
        lines << "ASSIGN #{v[:next]} = BINOP #{v[:item]} + 1 u64;"
        lines << "ASSIGN (*#{v[:borrow]}).1 = BINOP #{v[:len]} + #{WIDTH} usize;"
        lines << "DROP #{v[:borrow]};"
        lines << "GOTO #{v[:HEAD]}"
      end
      extra[(first + i + 2).to_s] = lines.map { |s| "\t\t#{s}" }.join("\n")
    end
    blocks.merge!(extra)
  end
end
