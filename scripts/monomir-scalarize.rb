# Scalarize a two-arm enum constructed by an inlined iterator and immediately
# matched. Keep the discriminant and the payload in separate scalar locals.
# Only the dump's simple local-to-local moves and scalar reads are eligible.
module MonomirScalarize
  module_function

  # Move initial clears out of the prologue when the first mention of a
  # local dominates all its uses and cannot be re-entered. Include address
  # formation as a use. This keeps panic-only formatting buffers off the
  # success path without resetting a loop-carried value.
  def clear_sites(blocks)
    return {} unless blocks.size.between?(2, 256) && blocks.key?("0")

    uses = Hash.new { |h, name| h[name] = [] }
    successors = {}
    predecessors = Hash.new { |h, n| h[n] = [] }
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
      unless once.key?(first)
        work = successors[first].dup
        seen = {}
        until work.empty?
          n = work.pop
          next if seen[n]
          seen[n] = true
          work.concat(successors.fetch(n))
        end
        once[first] = !seen[first]
      end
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

  def run(body, types)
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
