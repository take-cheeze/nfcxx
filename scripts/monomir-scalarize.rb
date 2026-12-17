# Local optimizations of monomorphised MIR before Path B SSA.
# Borrow checking always sees the unmodified program.
module MonomirScalarize
  module_function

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
              when /\ASWITCH var\d+ \{ ([\d, ]+) \}\z/ then $1.scan(/\d+/)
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

  # A scalar used only by value until its final shared borrow can remain
  # in SSA up to that point. Materialize it once in an addressable slot.
  # Reject repeated borrows, aliases, cycles and subsequent direct uses.
  def spill_final_borrows(blocks, locals, successors)
    return if successors.empty?
    types = locals.to_h
    fresh = types.keys.map { |v| v.delete_prefix("var").to_i }.max.to_i + 1
    blocks.each do |n, text|
      text.scan(/^\t\tASSIGN (var\d+) = &(var\d+);$/) do |dst, src|
        next unless types[src]&.match?(/\A[ui](?:8|16|32|64|size)\z/)
        next unless types[dst] == "&#{types[src]}"
        borrow = "\t\tASSIGN #{dst} = &#{src};"
        uses = /\b#{src}\b/
        refs = blocks.values.flat_map { |b| b.lines.grep(uses) }
        next unless refs.count { |line| line.include?("&") } == 1
        next if blocks[n].partition(borrow).last.match?(uses)
        next if reachable(successors, n).any? { |k| blocks[k].match?(uses) }
        tmp = "var#{fresh}"
        fresh += 1
        locals << [tmp, types[src]]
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

    # Only follow unique incoming edges. Reject a candidate if it can
    # reach itself, even through blocks that never name the local.
    once = {}
    sites = {}
    uses.each do |v, ns|
      first = ns.first
      next if first == "0"
      next unless ns.all? do |n|
        seen = {}
        while n != first && n != "0" && !seen[n] && predecessors[n].size == 1
          seen[n] = true
          n = predecessors[n].first
        end
        n == first
      end
      once[first] = !reachable(successors, first).include?(first) unless once.key?(first)
      sites[v] = first if once[first]
    end
    sites
  end

  # An explicit integer array literal writes every byte. Only discard the
  # clear when this is the first mention in the block chosen for it. A
  # prior address escape, a self read, or a partial initializer keeps it.
  def full_array_write?(block, name, ty)
    array = ty.match(/\A\[[ui](?:8|16|32|64|size);\s*(\d+)\]\z/)
    return false unless array && block
    first = block.each_line.find { |line| line.match?(/\b#{name}\b/) }
    return false unless first
    fields = first.strip[/\AASSIGN #{name} = \[ ((?:(?:arg|var)\d+, )+)\];\z/, 1]
    fields && fields.count(",") == array[1].to_i && !fields.match?(/\b#{name}\b/)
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
    body.scan(/^\t\tSWITCH (var\d+) \{ (\d+), (\d+) \}$/) do |dst, empty, full|
      sources = body.scan(/^\t\tASSIGN #{dst} = =(var\d+);$/).flatten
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
