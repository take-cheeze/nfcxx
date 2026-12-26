require_relative "monomir-std"   # (int_bit_length)

# Local optimizations of monomorphised MIR before Path B SSA.
# Borrow checking always sees the unmodified program.
module MonomirScalarize
  module_function

  # Track inclusive upper bounds through unsigned arithmetic.
  UNSIGNED_MAX = {"u8" => 255, "u16" => 65535, "u32" => (1 << 32) - 1,
                  "u64" => (1 << 64) - 1, "usize" => (1 << 64) - 1}.freeze

  def unsigned_bound(rhs, upper, types)
    case rhs
    when /\A=((?:var|arg)\d+)\z/
      return upper[$1]
    when /\ACAST ((?:var|arg)\d+) as (\w+)\z/
      src, ty = $1, $2
      return unless UNSIGNED_MAX[ty] && UNSIGNED_MAX[types[src]]
      a = upper.fetch(src, UNSIGNED_MAX[types[src]])
      b = UNSIGNED_MAX[ty]
      return a < b ? a : b
    when /\ABINOP ((?:var|arg)\d+) (>>|&|%|<|<=) \+?(\d+) (\w+)\z/
      src, op, value, ty = $1, $2, $3.to_i, $4
      max = UNSIGNED_MAX[types[src]]
      return unless max && (ty == types[src] || op == ">>")
      limit = upper.fetch(src, max)
      case op
      when ">>" then limit >> value if value < int_bit_length(max)
      when "%" then (limit < value - 1 ? limit : value - 1) if value.between?(1, max)
      when "&"
        # Every bit the input could set must survive the mask.
        needed = (1 << int_bit_length(limit)) - 1
        yield "=#{src}" if (needed & value) == needed
        limit < value ? limit : value
      when "<", "<="
        yield "true" if value <= max && (op == "<" ? limit < value : limit <= value)
        nil
      end
    end
  end

  # Merge only facts established on every incoming path. Use one pass
  # in dump order: an unseen predecessor (including a loop back edge)
  # contributes no facts, so we never assume an invariant at a header.
  def incoming_bounds(paths)
    return {} if paths.empty? || paths.any?(&:empty?)
    upper = paths.first.dup
    paths.drop(1).each do |path|
      upper.delete_if { |name, _| !path.key?(name) }
      upper.each_key { |name| upper[name] = upper[name] > path[name] ? upper[name] : path[name] }
    end
    upper
  end

  def simplify_bounds(blocks, locals, params, byte_bounds = nil)
    return unless blocks.values.any? { |text| text.match?(/ (?:>>|&|%|<|<=) \+?\d+ /) }
    types = locals.to_h
    params.each_with_index { |ty, i| types["arg#{i}"] = ty }
    edges = successors_for(blocks)
    preds = Hash.new { |h, id| h[id] = [] }
    edges.each { |id, targets| targets.each { |t| preds[t] << id } }
    outgoing = {}
    blocks.each do |id, text|
      upper = id == "0" ? {} : incoming_bounds(preds[id].map { |p| outgoing.fetch([p, id], {}) })
      next if upper.empty? && !text.match?(/ (?:>>|&|%|<|<=) \+?\d+ /)
      blocks[id] = text.lines.map do |line|
        # Only plain branches preserve facts. Calls, indirect stores,
        # drops and unknown operations invalidate every tracked value.
        next line if line.match?(/^\t\t(?:IF var\d+ goto \d+ else \d+|GOTO \d+)$/)
        assign = line.match(/^\t\tASSIGN ((?:var|arg)\d+) = (.+);$/)
        unless assign
          if byte_bounds && line.include?('"transmute"')
            cast = line.match(/^\t\tCALL (var\d+) = "transmute"<(u16|u32|u64|usize),\[u8; (2|4|8)\],>\(((?:var|arg)\d+), \) goto \d+ else (\d+)$/)
            if cast && upper[cast[4]] && types[cast[4]] == cast[2] && blocks[cast[5]] == "\t\tDIVERGE"
              byte_bounds[id] = [cast[1], cast[3].to_i, upper[cast[4]]]
            end
          end
          upper.clear
          next line
        end
        dst, rhs = assign.captures
        # Read before killing the destination for in-place operations.
        bound = unsigned_bound(rhs, upper, types) { |value| line = line.sub(rhs, value) }
        upper.delete(dst)
        upper[dst] = bound if bound && UNSIGNED_MAX[types[dst]]
        line
      end.join
      edges.fetch(id, []).each { |t| outgoing[[id, t]] = upper }
      # The comparison must directly feed the branch. A shared target
      # would also be reachable without satisfying the comparison.
      next unless edges[id]&.size == 2
      cmp = text.match(/^\t\tASSIGN (var\d+) = BINOP ((?:var|arg)\d+) (<|<=) (\d+) (\w+);\n\t\tIF \1 goto (\d+) else \d+\z/)
      next unless cmp
      _, src, op, value, ty, target = cmp.captures
      next unless types[src] == ty && UNSIGNED_MAX[ty]
      limit = value.to_i - (op == "<" ? 1 : 0)
      next unless limit.between?(0, upper.fetch(src, UNSIGNED_MAX[ty]))
      outgoing[[id, target]] = upper.merge(src => limit)
    end
  end

  # A mask iterator needs the byte containing the first set bit. Fold
  # the division into the lookup only when both temporaries are private.
  def byte_scans(blocks)
    scans = {}
    blocks.each do |id, text|
      next unless text.include?('"cttz_nonzero"')
      call = text.match(/^\t\tCALL (var\d+) = "cttz_nonzero"<(?:u64|usize),>\(var\d+, \) goto (\d+) else \d+\z/)
      next unless call
      bits, target = call.captures
      tail = blocks[target]
      next unless tail && target != "0"
      div = tail.match(/\A\t\tASSIGN (var\d+) = CAST #{bits} as usize;\n\t\tASSIGN var\d+ = BINOP \1 \/ 8 usize;/)
      next unless div
      uses ||= blocks.values.join("\n").scan(/\bvar\d+\b/).tally
      next unless uses[bits] == 2 && uses[div[1]] == 2
      edges ||= successors_for(blocks)
      next unless edges.select { |_, targets| targets.include?(target) }.keys == [id]
      blocks[target] = tail.sub(div[0], div[0].sub("BINOP #{div[1]} / 8 usize", "=#{div[1]}"))
      scans[id] = true
    end
    scans
  end

  # A SWITCH whose arms are all one block (what is left of mrustc's drop
  # of a partly moved enum once its arms turn out to have nothing to do)
  # is a GOTO, and that block is part of this one if nothing else goes
  # there. The rewrites below then see the blocks as without the drop.
  def one_way_switches(functions)
    functions.each do |fn|
      body = fn[:body] or next
      # (a session's worker keeps the result for the functions that an edit leaves as they are)
      fn[:body] = if defined?(MonomirMemo)
                    MonomirMemo.keep(:one_way_switches, body) { without_one_way_switches(body).freeze }
                  else
                    without_one_way_switches(body)
                  end
    end
  end

  def without_one_way_switches(body)
    return body unless one_way_switch?(body)
    blocks = body.scan(/^\t(\d+): \{\n(.*?)\n\t\}$/m).to_h
    # The number of terminators that name a block, counted where it is asked for. (Any number of a terminator: a value
    # counted as a block only keeps that block.)
    ends = blocks.values.map { |text| text[((text.rindex("\n") || -1) + 1)..] }
    uses = Hash.new { |known, n| known[n] = ends.count { |line| line.include?(n) && line.match?(/(?<![\w@.])#{n}\b/) } }
    head = body.index(/^\t\d+: \{\n/) || 0
    joined = ->(kept) { kept.map { |id| "\t#{id}: {\n#{blocks[id]}\n\t}" }.join("\n") }
    # (the blocks follow each other to the end; a body that has anything else there is left as it is)
    ended = body.end_with?("\n") ? "\n" : ""
    return body unless body.byteslice(body[0, head].bytesize..) == joined.call(blocks.keys) + ended
    last = ended.empty? ? blocks.keys.last : nil   # (a block with no line after it stays)
    moved = {}   # a block that is part of another now
    blocks.each_key do |id|
      while !moved[id] && (text = blocks[id]) && (at = text.start_with?("\t\tSWITCH ") ? 0 : text.rindex("\n\t\tSWITCH ")&.succ) &&
            (targets = text[/ \{ (\d+(?:, \d+)*) \}\z/, 1]) && (targets = targets.split(", ").uniq).size == 1
        target = targets[0]
        rest = blocks[target]
        alone = rest && !moved[target] && target != id && target != "0" && uses[target] == 1
        blocks[id] = text[0, at] + (alone ? rest : "\t\tGOTO #{target}")
        moved[target] = true if alone
      end
    end
    body[0, head] + joined.call(blocks.keys.reject { |id| moved[id] && id != last }) + ended
  end

  # Whether a line of the body is a SWITCH with one target. (Not one pattern for all of it: a back reference keeps
  # Ruby from matching in linear time, and every function of the module is asked.)
  def one_way_switch?(body)
    at = 0
    while (at = body.index("\t\tSWITCH ", at))
      line = body[at...(body.index("\n", at) || body.size)]
      targets = line[/ \{ (\d+(?:, \d+)*) \}\z/, 1]
      return true if targets && targets.split(", ").uniq.size == 1
      at += line.size
    end
    false
  end

  # Summarize an enum arm that forwards its second argument to a
  # direct call with a unit tuple. An optional function item is inert.
  # Reject cleanup, side effects, and wrappers with a live old result.
  def forwarding_arms(functions, types)
    wrappers = {}
    functions.each do |fn|
      body = fn[:body]
      next unless body && body.include?("SWITCH arg0 {")
      sig = fn[:header].match(/\A([\w$]+)\((\w+), (\w+)(, fn [\w$]+)?\): (\w+)\z/)
      next unless sig
      name, enum, env, item, ret = sig.captures
      info = types[enum]
      next unless info && info[:tag] && !info[:drop]
      cfg = body.scan(/^\t(\d+): \{\n(.*?)\n\t\}/m).to_h
      switch = cfg["0"]&.match(/\A\t\tSWITCH arg0 \{ (\d+), (\d+) \}\z/)
      next unless switch
      switch.captures.each_with_index do |entry, variant|
        next unless info[:fields].dig(variant, :type) == "()"
        call = cfg[entry]&.match(/\A\t\tASSIGN (var\d+) = \( \);\n\t\tCALL (var\d+) = ([\w$]+)\(arg1, \1, \) goto (\d+) else (\d+)\z/)
        next unless call && cfg[call[5]] == "\t\tDIVERGE"
        unit, result, target, resume = call.captures
        next unless body.include?("\tlet #{unit}: ();\n") && body.include?("\tlet #{result}: #{ret};\n")
        tail = cfg[resume]
        move = tail&.match(/\A\t\tDROP (var\d+) IF (df\d+);\n\t\tASSIGN \1 = =#{result};\n\t\tSETFLAG \2 = 1;\n\t\tGOTO (\d+)\z/)
        if move
          next unless body.include?("\tlet #{move[2]} = 0;\n")
          result = move[1]
          tail = cfg[move[3]]
        end
        next unless tail == "\t\tASSIGN RETURN = =#{result};\n\t\tRETURN"
        wrappers[[name, enum, variant.to_s, env, !item.nil?]] = target
      end
    end
    wrappers
  end

  # Thread only the known incoming edge. Keep the join intact for all
  # other callers and preserve its capture construction and unwind edge.
  def forward_known_arms(blocks, locals, wrappers)
    return if wrappers.empty?
    blocks.each do |id, text|
      next unless text.include?(" = ENUM ")
      edge = text.match(/^\t\tASSIGN (var\d+) = ENUM (\w+) ([01]) \{ \};\n\t\tASSIGN (var\d+) = =\1;\n\t\tGOTO (\d+)\z/)
      next unless edge
      _, enum, variant, dst, join = edge.captures
      call = blocks[join]&.match(/\A(\t\tASSIGN (var\d+) = &(?:var|arg)\d+;\n\t\tASSIGN (var\d+) = \{ \2, \}: (\w+);\n)\t\tCALL (var\d+|RETURN) = ([\w$]+)\(#{dst}, \3, (fn [^()\n]+, )?\)( goto \d+ else \d+)\z/)
      next unless call
      setup, ref, capture, env, out, wrapper, item, edges = call.captures
      next if [ref, capture].include?(dst)
      target = wrappers[[wrapper, enum, variant, env, !item.nil?]]
      next unless target
      unit = "var#{locals.map { |n, _| n[3..].to_i }.max + 1}"
      locals << [unit, "()"]
      blocks[id] = text.sub(/\t\tGOTO \d+\z/) do
        "#{setup}\t\tASSIGN #{unit} = ( );\n\t\tCALL #{out} = #{target}(#{capture}, #{unit}, )#{edges}"
      end
    end
  end

  # Keep the assignment for subsequent uses. Branch on the original
  # boolean so a comparison can feed the jump without materializing !x.
  def branch_on_input(blocks, locals)
    types = locals.to_h
    blocks.each do |n, text|
      next unless text.include?("UNIOP ! ")
      m = text.match(/^\t\tASSIGN (var\d+) = UNIOP ! (var\d+);\n\t\tIF \1 goto (\d+) else (\d+)\z/)
      next unless m && m[1] != m[2] && types[m[1]] == "bool" && types[m[2]] == "bool"
      blocks[n] = text.sub(/^\t\tIF .*\z/) { "\t\tIF #{m[2]} goto #{m[4]} else #{m[3]}" }
    end
  end

  # A wrapper constructs either variant, then a shared block moves the
  # result and immediately matches it. Copy that short block onto known
  # incoming edges so each can jump straight to the selected arm.
  def thread_enum_moves(blocks, locals)
    types = locals.to_h
    blocks.each do |pred, block|
      next unless block.include?(" = ENUM ")
      # If the predecessor already moved the constructed value, only
      # the discriminant test remains at the join. A reference drop has
      # no destructor and cannot change the active variant.
      moved = block.match(/^\t\tASSIGN (var\d+) = ENUM (\S+) ([01]) \{ [^;\n]*\};\n((?:\t\tDROP var\d+;\n)?)\t\tASSIGN (var\d+) = =\1;\n\t\tGOTO (\d+)\z/)
      if moved
        src, ty, variant, drop, dst, target = moved.captures
        next unless reference_drops?(drop, types)
        next unless src != dst && types[src] == ty && types[dst] == ty
        test = blocks[target]&.match(/\A\t\tSWITCH #{dst} \{ (\d+), (\d+) \}\z/)
        next unless test
        blocks[pred] = block.sub(/\t\tGOTO #{target}\z/) { "\t\tGOTO #{test[1 + variant.to_i]}" }
        next
      end
      ctor = block.match(/^\t\tASSIGN (var\d+) = ENUM (\S+) ([01]) \{ [^;\n]*\};\n(?:\t\tSETFLAG df\d+ = (?:[01]|!df\d+);\n)*\t\tGOTO (\d+)\z/)
      next unless ctor
      src, ty, variant, target = ctor.captures
      text = blocks[target]
      next unless text && text.include?("SWITCH ")

      # Reference drops have no destructor. Preserve them and any flag
      # updates on the threaded edge, in their original order.
      drops = text[/\A(?:\t\tDROP var\d+;\n)*/]
      next unless reference_drops?(drops, types)
      # Only a move and an optional integer default may precede the
      # switch. An intervening write to the result invalidates the tag.
      join = text.delete_prefix(drops).match(/\A\t\tASSIGN (var\d+) = =#{src};\n(?:\t\tASSIGN (var\d+) = -?\d+ [ui](?:8|16|32|64|size);\n)?\t\tSWITCH \1 \{ (\d+), (\d+) \}\z/)
      next unless join
      dst, extra, left, right = join.captures
      next if src == dst || extra == dst
      next unless types[src] == ty && types[dst] == ty

      moves = text[0...text.index("\t\tSWITCH ")]
      arm = variant == "0" ? left : right
      blocks[pred] = block.sub(/\t\tGOTO #{target}\z/) { moves + "\t\tGOTO #{arm}" }
    end
  end

  # Split a pair of integer fields when its only borrow is used for
  # field reads and an in-place increment. Reuse the reference local for
  # the second field so SSA can keep a loop's bound invariant.
  def scalarize_pairs(body, types)
    return body unless body.include?(" = &mut var") && body.include?(" = { ")

    locals = body.scan(/^\tlet (var\d+): (.+);$/).to_h
    body.scan(/^\t\tASSIGN (var\d+) = &mut (var\d+);$/) do |ref, pair|
      ty = locals[pair]
      next unless ty && locals[ref] == "&mut #{ty}"
      info = types[ty]
      next unless info && !info[:tag] && !info[:drop] && info[:fields]&.size == 2
      a, b = info[:fields]
      int = a[:type]
      next unless int == b[:type] && int.match?(/\A[ui](?:8|16|32|64|size)\z/)
      next unless a[:off] == 0 && b[:off] > 0

      uses = body.lines.grep(/\b(?:#{pair}|#{ref})\b/)
      init = uses.grep(/^\t\tASSIGN #{pair} = /)
      next unless init.size == 1
      atom = /(?:-?\d+ #{int}|(?:var|arg)\d+)/
      m = init.first.match(/\A\t\tASSIGN #{pair} = \{ (#{atom}), (#{atom}), \}: #{Regexp.escape(ty)};\n\z/)
      next unless m && m.captures.none? { |v| v == pair || v == ref }
      decl = "\tlet #{pair}: #{ty};\n"
      ptr = "\tlet #{ref}: &mut #{ty};\n"
      borrow = "\t\tASSIGN #{ref} = &mut #{pair};\n"
      drop = "\t\tDROP #{ref};\n"
      accesses = uses - [decl, ptr, borrow, drop, "\t\tDROP #{pair};\n", init.first]
      next unless accesses.all? do |line|
        line.scan(/\b(?:#{pair}|#{ref})\b/).size == 1 &&
          (line.match?(/\A\t\tASSIGN var\d+ = =\(\*#{ref}\)\.[01];\n\z/) ||
           line.match?(/\A\t\tCALL \(\*#{ref}\)\.0 = "unchecked_add"<#{int},>\(var\d+, 1 #{int}, \) goto \d+ else \d+\n\z/))
      end

      body = body.sub(decl, "\tlet #{pair}: #{int};\n").sub(ptr, "\tlet #{ref}: #{int};\n")
      body = body.gsub(borrow, "").gsub(drop, "").gsub("(*#{ref}).0", pair).gsub("(*#{ref}).1", ref)
      values = m.captures.map { |v| v.start_with?("var", "arg") ? "=#{v}" : v }
      body = body.sub(init.first, "\t\tASSIGN #{pair} = #{values[0]};\n\t\tASSIGN #{ref} = #{values[1]};\n")
    end
    body
  end

  # The first word holds the tag and padding. A single record copied
  # from a different local can cover more complete words immediately
  # after it. Keep clears for partial words and inactive variant space.
  def enum_clear_start(info, idx, vals, dst, locals, types)
    return 8 unless vals.size == 1 && vals.first != dst && vals.first.match?(/\Avar\d+\z/)
    arm = info[:fields][idx]
    return 8 unless arm && arm[:off] == 0
    variant = types[arm[:type]]
    field = variant && variant[:fields][0]
    return 8 unless field && field[:off] == 8 && locals.find { |k, _| k == vals.first }&.last == field[:type]
    size = types.dig(field[:type], :size)
    size ? 8 + (size / 8) * 8 : 8
  end

  def successors_for(blocks)
    return {} unless blocks.size.between?(2, 256) && blocks.key?("0")

    successors = {}
    blocks.each do |n, text|
      term = text.lines.last.to_s.strip
      # An unrecognized terminator could hide a back edge. Do not use
      # the borrow checker's empty-successor fallback here.
      edges = case term
              when /\A(?:RETURN|DIVERGE)\z/ then []
              when /\A(?:GOTO|PANIC) (\d+)\z/ then [$1]
              when /\A(?:CALL|IF) .* goto (\d+) else (\d+)\z/ then [$1, $2]
              when /\ASWITCH var\d+(?:@\d+ \.\d+)? \{ ([\d, ]+) \}\z/ then $1.scan(/\d+/)
              else return {}
              end
      return {} unless edges.all? { |target| blocks.key?(target) }
      successors[n] = edges.uniq
    end
    successors
  end

  # Nonempty paths only, so a block reaches itself exactly on a cycle.
  def reachable(successors, start)
    seen = {}
    work = successors.fetch(start).dup
    until work.empty?
      n = work.pop
      next if seen[n]
      seen[n] = true
      work.concat(successors.fetch(n))
    end
    seen.keys
  end

  # Whether a block reaches itself: reachable(successors, start).include?(start), which stops where it is known.
  def cyclic?(successors, start)
    seen = {}
    work = successors.fetch(start).dup
    until work.empty?
      n = work.pop
      return true if n == start
      next if seen[n]
      seen[n] = true
      work.concat(successors.fetch(n))
    end
    false
  end

  # A scalar used only by value until its final shared borrow can remain
  # in SSA up to that point. Materialize it once in an addressable slot.
  # Reject repeated borrows, aliases, cycles and subsequent direct uses.
  def spill_final_borrows(blocks, locals, successors)
    return if successors.empty?
    types = locals.to_h
    fresh = types.keys.map { |v| v.delete_prefix("var").to_i }.max.to_i + 1
    # The number of lines with an `&` that name a local, counted once for all.
    borrows = Hash.new(0)
    blocks.each_value do |text|
      text.each_line { |line| line.scan(/\bvar\d+\b/).uniq.each { |v| borrows[v] += 1 } if line.include?("&") }
    end
    blocks.each do |n, text|
      text.scan(/^\t\tASSIGN (var\d+) = &(var\d+);$/) do |dst, src|
        next unless borrows[src] == 1
        next unless types[src]&.match?(/\A[ui](?:8|16|32|64|size)\z/)
        next unless types[dst] == "&#{types[src]}"
        borrow = "\t\tASSIGN #{dst} = &#{src};"
        uses = /\b#{src}\b/
        next if blocks[n].partition(borrow).last.match?(uses)
        next if reachable(successors, n).any? { |k| blocks[k].match?(uses) }
        tmp = "var#{fresh}"
        fresh += 1
        locals << [tmp, types[src]]
        borrows[src] = 0
        blocks[n] = blocks[n].sub(borrow, "\t\tASSIGN #{tmp} = =#{src};\n\t\tASSIGN #{dst} = &#{tmp};")
      end
    end
  end

  # Move initial clears out of the prologue when the first mention of a
  # local dominates all its uses and cannot be re-entered. Include address
  # formation as a use. This keeps panic-only formatting buffers off the
  # success path without resetting a loop-carried value.
  def clear_sites(blocks, successors = successors_for(blocks))
    return {} if successors.empty?
    uses = Hash.new { |h, name| h[name] = [] }
    predecessors = Hash.new { |h, n| h[n] = [] }
    blocks.each do |n, text|
      successors[n].each { |to| predecessors[to] << n }
      text.scan(/\bvar\d+\b/).uniq.each { |v| uses[v] << n }
    end

    # Only follow unique incoming edges: they make a tree of the blocks, in which the first mention has to be above the
    # others. Reject a candidate if it can reach itself, even through blocks that never name the local.
    inside = tree_spans(blocks.keys, predecessors)
    once = {}
    sites = {}
    uses.each do |v, ns|
      first = ns.first
      next if first == "0"
      from, to = inside[first]
      next unless ns.all? { |n| n == first || (from && (at = inside[n]) && at[0] >= from && at[0] <= to) }
      once[first] = !cyclic?(successors, first) unless once.key?(first)
      sites[v] = first if once[first]
    end
    sites
  end

  # The blocks as a tree, each below its only predecessor (block 0 and one with several are at a top): the numbers in depth-first
  # order of a block and of the last one below it. A circle of blocks that nothing leads to has none.
  def tree_spans(names, predecessors)
    below = Hash.new { |h, n| h[n] = [] }
    tops = []
    names.each do |n|
      from = predecessors[n]
      n != "0" && from.size == 1 ? below[from.first] << n : tops << n
    end
    spans = {}
    count = 0
    tops.each do |top|
      work = [top]
      until work.empty?
        n = work.pop
        if spans[n]   # (all below it have their numbers)
          spans[n][1] = count - 1
        else
          spans[n] = [count, count]
          count += 1
          work << n
          work.concat(below[n]) if below.key?(n)
        end
      end
    end
    spans
  end

  # Follow every path up to the first reference to a tagged local. Only a
  # full copy or a constructor that clears the entire representation kills
  # the entry clear. A read, partial assignment or address escape keeps it.
  def overwritten_enums(blocks, successors, locals, types)
    return {} if successors.empty?
    local_types = locals.to_h
    candidates = {}
    locals.each do |name, ty|
      info = types[ty]
      tag = info && info[:tag]
      next unless tag && !info[:drop] && tag[:sub].empty?
      next unless info[:fields].dig(tag[:field], :off) == 0
      next if tag[:arms].empty?
      next unless tag[:arms].all? { |arm| arm[:val] && arm[:val] != "*" }
      candidates[name] = ty
    end
    return {} if candidates.empty?

    first = Hash.new { |h, v| h[v] = {} }
    blocks.each do |n, text|
      text.each_line do |line|
        line.scan(/\bvar\d+\b/).each do |v|
          next unless candidates[v] && !first[v].key?(n)
          next if line.strip.match?(/\ADROP #{v}(?: IF df\d+)?;\z/)
          rhs = line.strip[/\AASSIGN #{v} = (.+);\z/, 1]
          first[v][n] = rhs && !rhs.match?(/\b#{v}\b/) &&
                        (rhs.start_with?("ENUM #{candidates[v]} ") ||
                         (rhs.start_with?("=") && local_types[rhs[1..]] == candidates[v]))
        end
      end
    end
    candidates.select do |v, _|
      mentions = first[v]
      next false unless mentions.any? { |_, v| v == true }
      work = ["0"]
      visited = {}
      until work.empty?
        n = work.pop
        next if visited[n]
        visited[n] = true
        work.concat(successors.fetch(n)) unless mentions.key?(n)
      end
      visited.keys.all? { |n| !mentions.key?(n) || mentions[n] }
    end
  end

  # An explicit integer array literal writes every byte. Only discard the
  # clear when this is the first mention in the block chosen for it. A
  # prior address escape, a self read, or a partial initializer keeps it.
  def full_array_write?(block, name, ty)
    array = ty.match(/\A\[[ui](8|16|32|64|size);\s*(\d+)\]\z/)
    return false unless array && block
    width, count = array.captures
    first = block.each_line.find { |line| line.match?(/\b#{name}\b/) }
    return false unless first
    # A transmute from an integer of the same width is one complete store.
    cast = first.strip.match(/\ACALL #{name} = "transmute"<[ui](8|16|32|64),#{Regexp.escape(ty)},>\(((?:arg|var)\d+), \) goto \d+ else \d+\z/)
    return cast[2] != name && width.to_i * count.to_i == cast[1].to_i if cast
    fields = first.strip[/\AASSIGN #{name} = \[ ((?:(?:arg|var)\d+, )+)\];\z/, 1]
    fields && fields.count(",") == count.to_i && !fields.match?(/\b#{name}\b/)
  end

  # A literal [base, base + 1, ...] indexed by a bounded value can be
  # evaluated as base + index. Limit this to straight-line code with
  # immutable inputs. Never discard a bounds check or an escaping array.
  def fold_linear_arrays(body, params)
    return body unless body.include?(" = [ ") && body.include?("[var")
    return body unless body.scan(/^\t\d+: \{$/).size == 1
    return body if body.match?(/^\t\t(?!ASSIGN (?:var\d+|RETURN) = |RETURN$)/) || body.include?("&")

    types = body.scan(/^\tlet (var\d+): (.+);$/).to_h
    params.each_with_index { |ty, i| types["arg#{i}"] = ty }
    defs = {}
    body.scan(/^\t\tASSIGN (var\d+|RETURN) = (.+);$/) do |dst, rhs|
      return body if defs.key?(dst)
      defs[dst] = rhs
    end
    defs.each do |name, literal|
      array = types[name]&.match(/\A\[(u64|usize); (\d+)\]\z/)
      next unless array && literal.match?(/\A\[ (?:(?:arg|var)\d+, )+\]\z/)
      items = literal.scan(/(?:arg|var)\d+/)
      base = items.first
      next unless items.size == array[2].to_i && types[base] == array[1]
      next unless items.each_with_index.all? do |v, i|
        i.zero? || defs[v] == "BINOP #{base} + #{i} #{array[1]}"
      end
      next unless body.scan(/\b#{name}\b/).size == 3
      read = body.match(/^\t\tASSIGN (var\d+|RETURN) = =#{name}\[(var\d+)\];$/)
      next unless read && types[read[2]] == "usize"
      index = defs[read[2]]
      index = defs[$1] if index =~ /\ACAST (var\d+) as usize\z/
      bound = index&.match(/\ABINOP (?:var|arg)\d+ % (\d+) (?:u64|usize)\z/)
      next unless bound && bound[1].to_i.between?(1, items.size)

      body = body.sub("\tlet #{name}: #{types[name]};\n", "")
                 .sub("\t\tASSIGN #{name} = #{literal};\n", "")
                 .sub(read[0], "\t\tASSIGN #{read[1]} = BINOP #{base} + #{read[2]};")
    end
    body
  end

  # Fold adjacent, full-width copies through a private return temporary.
  # A second read, an escaped address or an intervening operation keeps it.
  def forward_return(stmts, size, body, ret)
    tmp = '$"retval"'
    uses = stmts.each_index.select { |i| stmts[i].include?(tmp) }
    return unless uses.size == 2 && uses[1] == uses[0] + 1
    first, last = uses
    return unless stmts[last] == "(copy #{size} %0 #{tmp})" && stmts[last + 1] == "(return)"
    src = stmts[first][/\A\(copy #{size} \$"retval" (\$"var\d+")\)\z/, 1]
    return unless src
    stmts[first, 2] = ["(copy #{size} %0 #{src})"]

    # QBE supplies a private sret buffer. Construct the result there if
    # this local never escapes and is otherwise only written, not read.
    name = src[2...-1]
    return unless body.include?("\tlet #{name}: #{ret};\n")
    return if stmts.each_with_index.any? { |st, i| i != first && st.match?(/%0\b/) }
    return unless body.lines.grep(/\b#{name}\b/).all? do |line|
      line.match?(/^\tlet #{name}: |^\t\tASSIGN RETURN = =#{name};$|^\t\tDROP #{name}(?: IF df\d+)?;$/) ||
        (line.match?(/^\t\tASSIGN #{name} = (?:ENUM |=(?:var|arg)\d+;)/) &&
         line.scan(/\b#{name}\b/).size == 1)
    end
    return if stmts.any? { |st| st.include?(src) && st.include?("(call ") }
    stmts.delete_at(first)
    stmts.map! { |st| st.gsub(src, "%0") }
    name
  end

  def scalarize_enums(body, types)
    return body unless body.include?("SWITCH ") && body.include?(" = ENUM ")

    locals = body.scan(/^\tlet (var\d+): (.+);$/).to_h
    copies = nil   # (a local => the locals that it is a copy of: found once for all switches, and again when one is rewritten)
    body.scan(/^\t\tSWITCH (var\d+) \{ (\d+), (\d+) \}$/) do |dst, empty, full|
      unless copies
        copies = {}
        body.scan(/^\t\tASSIGN (var\d+) = =(var\d+);$/) { |to, from| (copies[to] ||= []) << from }
      end
      sources = copies[dst] or next
      next unless sources.uniq.size == 1 && sources.size <= 2
      src = sources.first
      ty = locals[src]
      next unless ty && locals[dst] == ty && src != dst
      info = types[ty]
      next unless info && info[:tag] && !info[:drop] && info[:fields].dig(0, :type) == "()"

      variant = types[info[:fields].dig(1, :type)]
      payload = variant && variant[:fields].dig(0, :type)
      next unless payload && payload.match?(/\A&?[ui](?:8|16|32|64|size)\z/)

      # Every occurrence must be accounted for, including uses in other blocks.
      # In particular no address of either local may escape.
      uses = body.lines.grep(/\b(?:#{src}|#{dst})\b/)
      constructors = uses.grep(/^\t\tASSIGN #{src} = ENUM #{Regexp.escape(ty)} /)
      next unless constructors.size == 2
      none = "\t\tASSIGN #{src} = ENUM #{ty} 0 { };\n"
      some = constructors.find { |s| s.match?(/^\t\tASSIGN #{src} = ENUM #{Regexp.escape(ty)} 1 \{ var\d+, \};$/) }
      next unless constructors.include?(none) && some
      value = some[/ 1 \{ (var\d+), \};$/, 1]
      next unless locals[value] == payload
      move = "\t\tASSIGN #{dst} = =#{src};\n"
      switch = "\t\tSWITCH #{dst} { #{empty}, #{full} }\n"
      reads = uses - constructors - [move, switch, "\tlet #{src}: #{ty};\n", "\tlet #{dst}: #{ty};\n"]
      next unless uses.count(switch) == 1
      next unless reads.all? do |line|
        (line.match?(/\A\t\tASSIGN var\d+ = (?:=#{dst}@1 \.0|=\(\*#{dst}@1 \.0\)|BINOP #{dst}@1 \.0 [^;"]+);\n\z/) ||
          line.match?(/\A\t\tCALL var\d+ = \w+\((?:var\d+, )*#{dst}@1 \.0, \) goto \d+ else \d+\n\z/)) &&
          line.scan(/\b(?:#{src}|#{dst})\b/).size == 1
      end

      # The move can sit at the join (ranges) or on both incoming
      # edges (slice iterators). Only reference drops may intervene, so
      # writing the payload early cannot clobber an observable value.
      shared = sources.size == 1
      tail = shared ? move + switch : switch
      join = body.match(/^\t(\d+): \{\n((?:\t\tDROP var\d+;\n)*)#{Regexp.escape(tail)}/)
      next unless join && reference_drops?(join[2], locals)
      edge = (shared ? "" : move) + "\t\tGOTO #{join[1]}\n"
      arms = [[none, empty], [some, full]].map do |ctor, target|
        m = body.match(/#{Regexp.escape(ctor)}((?:\t\tDROP var\d+;\n)*)#{Regexp.escape(edge)}/)
        break unless m && reference_drops?(m[1], locals)
        [m[0], ctor + m[1] + join[2] + "\t\tGOTO #{target}\n"]
      end
      next unless arms
      copies = nil
      arms.each { |before, after| body = body.sub(before, after) }
      body = body.sub("\tlet #{src}: #{ty};", "\tlet #{src}: bool;")
                 .sub("\tlet #{dst}: #{ty};", "\tlet #{dst}: #{payload};")
                 .sub(none, "\t\tASSIGN #{src} = false;\n")
                 .sub(some, "\t\tASSIGN #{dst} = =#{value};\n\t\tASSIGN #{src} = true;\n")
                 .sub(tail, "\t\tIF #{src} goto #{full} else #{empty}\n")
                 .gsub(/\b#{dst}@1 \.0\b/, dst)
    end
    body
  end

  def reference_drops?(text, locals)
    text.scan(/var\d+/).all? { |v| locals[v]&.start_with?("&") }
  end
end
