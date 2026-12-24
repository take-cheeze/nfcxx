# Types that own values of their own kind through a Box or a Vec, for scripts/monomir-to-pathb.rb --borrow
# (docs/notes/mrustc-borrowck.md, "Recursive types"): `struct Node { v: i32, next: Option<Box<Node>> }`.
#
# scripts/monomir-std.rb puts what a container owns into its bytes, which has no end here. The types of such a cycle
# (Node, Option<Box<Node>>, its Some, Box<Node>) are a family, and a value of any of them is one record of the same size:
# every field that a member has outside the family once, and a tag. A field that is a member is the whole record, at offset
# 0. So `h`, `*h`, `h.next` and `*h.next` are one place, which stands for all the values that the root owns:
#
# - A loan of a part covers every node. Rust knows more (`&mut t.left` and `&mut t.right` are apart), so what the checker
#   finds at a statement that uses a part, or a reference to a member, is no error but a refusal (`(approximate 1)`).
#   A conflict with the use of a whole local (its assignment, move, end) is one in Rust too.
# - A reference in the record stands for the one in each node. Only a whole local is written over; a store into a part, or
#   through a reference, joins what is stored with what was there (:join below), and a node is made by :link.
# - The value has no drop obligation, and its drops are left out: the end or the assignment of its storage follows
#   and conflicts with what is still borrowed, and a type with an `impl Drop` in it is no family.
module MonomirRecursive
  LINK = 'nfcxx::link'
  JOIN = 'nfcxx::join'
  TAKE = 'nfcxx::take'
  UNKNOWN = 'nfcxx::unknown'
  HELPERS = [LINK, JOIN, TAKE, UNKNOWN].freeze

  module_function

  # The families of TYPES, as arrays of type names. (MonomirStd.held_types says what a value holds.)
  def families(types)
    after = {}
    reach = lambda do |ty|
      after[ty] ||= begin
        seen = {}
        work = MonomirStd.held_types(ty, types).dup
        until work.empty?
          x = work.pop
          next if seen[x]
          seen[x] = true
          work.concat(MonomirStd.held_types(x, types))
        end
        seen
      end
    end
    done = {}
    out = []
    types.each_key do |ty|
      next if done[ty] || MonomirStd.contents(ty, types).nil? || !reach.call(ty)[ty]
      all = reach.call(ty).keys.select { |x| reach.call(x)[ty] }
      all.each { |x| done[x] = true }
      out << all if all.all? { |x| types[x] } && !MonomirStd.drop_uses?(ty, types) && !MonomirStd.holds_unsafe_cell?(ty, types)
    end
    out
  end

  # The records of family ALL, as {type => record}: SIZE_OF gives the size and alignment of the other types. nil when it has none.
  def records(all, types, size_of)
    member = all.to_h { |x| [x, true] }
    at = 0
    parts = []
    offs = {}
    all.each do |ty|
      next if MonomirStd.contents(ty, types)
      own = types[ty][:tag] && types[ty][:tag][:sub].to_s.empty? ? types[ty][:tag][:field] : nil
      types[ty][:fields].each_with_index do |f, i|
        x = f[:type].strip
        next if member[x] || i == own
        size, align = size_of.call(x)
        next if size == 0
        return nil if align > 8 || !MonomirStd.sized?(x, types)
        at = (at + align - 1) / align * align
        offs[[ty, i]] = at
        parts << [at, x]
        at += size
      end
    end
    tag = (at + 7) / 8 * 8
    size = tag + 8
    return nil if size > 4096
    all.to_h do |ty|
      t = types[ty]
      kind, elem = MonomirStd.contents(ty, types)
      mark = {off: tag, type: 'usize'}
      own = t[:tag] && t[:tag][:sub].to_s.empty? ? t[:tag][:field] : nil
      fields = if kind == :box
                 [{off: 0, type: elem}, mark]
               elsif kind
                 [mark, mark, mark, {off: 0, type: elem}]
               else
                 t[:fields].each_with_index.map { |f, i| {off: i == own ? tag : offs[[ty, i]] || 0, type: f[:type].strip} }
               end
      new = t.merge(size: size, align: 8, fields: own ? fields : fields + [mark], family: {parts: parts, tag: tag})
      new[:model] = {kind: kind, elem: elem, at: [0]} if kind
      # (Every variant's test is one of the tag. Its value says nothing: no store of a tag is translated.)
      new[:tag] = t[:tag].merge(field: own || fields.length, sub: '') if t[:tag]
      [ty, new]
    end
  end

  def family(ty, types)
    t = types[ty.to_s.strip]
    t && t[:family]
  end

  def layout(name, types)
    t = types[name]
    parts = t[:family][:parts].each_with_index.map do |(off, x), i|
      return nil if types[x] && !borrow_layout?(x, types)
      ["\"p#{i}\"", off, type_size_align(x, types)[0], rust_type_to_pathb(x, types)]
    end
    parts << ['"tag"', t[:family][:tag], 8, 'unsigned_long']
    at = 0
    fields = parts.flat_map do |id, o, n, pt|
      gap = o > at ? ["(field \"b#{at}\" #{at} (array #{o - at} unsigned_char))"] : []
      at = o + n
      gap << "(field #{id} #{o} #{pt})"
    end
    "(borrow-layout (struct #{name.inspect}) #{t[:size]} #{t[:align]} #{fields.join(' ')})"
  end

  # Whether PLACE is a part of a family's value: its path goes on from one.
  def part?(place, types, locals, params)
    steps(place, types, locals, params)[0]
  end

  # [whether PLACE goes on from a family's value, whether it reaches one through a reference, its type]
  def steps(place, types, locals, params)
    p = parse_place(place)
    cur = local_type(p[:root], locals, params).to_s.strip
    inside = false
    reached = false
    p[:ops].each do |w|
      inside ||= !family(cur, types).nil? && w[:k] != :deref
      cur = w[:k] == :deref ? type_deref_once(cur, types)[0].to_s.strip : apply_wrapper_ty(cur, w, types).to_s
      reached = true if w[:k] == :deref && family(cur, types)
    end
    [inside, reached, cur]
  end

  # The places in the text of a statement.
  def places(line)
    out = []
    at = 0
    while (m = line.match(/\b(?:var|arg)\d+\b|\bRETURN\b/, at))
      from = m.begin(0)
      to = m.end(0)
      loop do
        if (n = line[to..].match(/\A ?(?:\.\d+|@\d+|\[(?:var|arg)?\d+\])/))
          to += n[0].length
        elsif line[to] == ')' && from >= 2 && line[from - 2, 2] == '(*'
          to += 1
          from -= 2
        else
          break
        end
      end
      out << line[from...to]
      at = [to, m.end(0)].max
    end
    out
  end

  # BODY, a function's MIR, with what it does to a family's values said as above.
  def rewrite(body, types, locals, params)
    names = (@names ||= types.keys.select { |ty| types[ty][:family] })
    return body if names.empty? || (locals.values + params).none? { |t| names.any? { |ty| t.include?(ty) } }
    Rewriter.new(types, locals, params).run(body)
  end

  # The statements that use a part of a family's value after its move, which the checker cannot see: the bytes of a part are
  # those of the whole. The block says of a place and `true` whether it is such a part, and of a place and `false` whether a
  # by-value use moves it. (A move out of what a reference refers to is an error of mrustc's own.)
  class Moves
    def initialize(body, &kind)
      @kind = kind
      @lines = body.lines
      @blocks = {}
      now = nil
      @lines.each_with_index do |ln, i|
        if (m = ln.match(/\A\t(\d+): \{/))
          now = @blocks[m[1]] = []
        elsif ln.start_with?("\t\t") && now
          now << i
        end
      end
      @texts = @blocks.transform_values { |is| is.map { |i| @lines[i].strip.sub(/;\z/, '') } }
    end

    # {line index => true}
    def errors
      return {} unless @lines.any? { |ln| ln.include?('=') && moves(ln.strip.sub(/;\z/, '')).any? }
      entry = {@blocks.keys.first => []}
      work = [@blocks.keys.first]
      until work.empty?
        n = work.shift
        out = entry[n].dup
        @blocks[n].each { |i| step(i, out, nil) }
        next_blocks(n).each do |t|
          next unless @blocks[t]
          was = entry[t]
          joined = ((was || []) | out).sort
          next if was == joined
          entry[t] = joined
          work << t unless work.include?(t)
        end
      end
      found = {}
      entry.each { |n, before| state = before.dup; @blocks[n].each { |i| step(i, state, found) } }
      found
    end

    private

    def next_blocks(n)
      last = @texts[n].last.to_s
      return last.scan(/ = (\d+)/).flatten.select { |x| @blocks[x] }.uniq if last.start_with?('SWITCHVALUE')
      targets = last[/ \{ ([^{}]*) \}\z/, 1] if last.start_with?('SWITCH')
      targets ||= last[/(?:\bgoto|\AGOTO) \d+(?: else \d+)?\z/]
      targets.to_s.scan(/\d+/).select { |x| @blocks[x] }
    end

    # The path of a place, a string that starts with the paths of the places it is a part of.
    def path(place)
      p = parse_place(place)
      p[:root] + p[:ops].map { |w| w[:k] == :field ? ".#{w[:idx]}/" : w[:k] == :downcast ? "@#{w[:idx]}/" : w[:k] == :index ? '[]/' : '*/' }.join
    end

    def moves(text)
      text = text.sub(/\AASSIGN \S.*? = =/, '=')
      ops = if text.start_with?('=') then [text[1..]]
            elsif text =~ /\ACALL .+? = \S+?\((.*)\) goto/ || text =~ /\AASSIGN .+? = (?:ENUM \S+ \d+ )?[{(\[](?!\*)(.*)[})\]]/ then split_top($1)
            else []
            end
      ops.map(&:strip).select { |o| o.match?(/\A(?:\(\*|var|arg)/) && @kind.call(o, true) && @kind.call(o, false) }
    end

    def step(i, state, found)
      text = @lines[i].strip.sub(/;\z/, '')
      if text.start_with?('SCOPEEND', 'TWOPHASE')
        roots = text.split.drop(1)
        state.reject! { |m| roots.include?(m[/\A\w+/]) } if text.start_with?('SCOPEEND')
        return
      end
      return if text.start_with?('DROP', 'CALLEE', 'SETFLAG') || state.empty? && moves(text).empty?
      if text =~ /\ASWITCH (.+) \{ ([^}]*) \}\z/ && drop_switch?($1, $2.split(',').map(&:strip).reject(&:empty?), @texts.transform_values { |ls| ls.join("\n") })
        return
      end
      dest = text[/\A(?:ASSIGN|CALL) (.+?) = /, 1]&.strip
      read = dest ? text.sub(/\A(?:ASSIGN|CALL) .+? = /, '') : text
      to = dest && path(dest)
      if found
        used = MonomirRecursive.places(read).map { |p| path(p) }
        bad = used.any? { |u| state.any? { |m| under?(m, u) || under?(u, m) } }
        bad ||= to && state.any? { |m| m != to && under?(to, m) }
        found[i] = true if bad
      end
      moves(text).each { |p| state << path(p) unless state.include?(path(p)) }
      state.reject! { |m| under?(m, to) } if to
    end

    # Whether the place X is Y or a part of it.
    def under?(x, y)
      x.start_with?(y) && (x.length == y.length || !x[y.length].match?(/\w/))
    end
  end

  class Rewriter
    def initialize(types, locals, params)
      @types = types
      @locals = locals.dup
      @params = params
      @next_local = (@locals.keys.filter_map { |n| n[/\Avar(\d+)\z/, 1] }.map(&:to_i).max || 0) + 1000
      @next_block = 91_000
      @lets = []
      @out = []
      @synthetic = {}
    end

    def run(body)
      moved = MonomirRecursive::Moves.new(body) { |place, own| own ? steps(place)[0] : !copy_type?(steps(place)[2], @types) }.errors
      body.each_line.with_index do |ln, at|
        text = ln.strip
        if moved[at]
          # A use of a part that was moved from: said as one of a local that was never set.
          approx(false)
          emit("ASSIGN #{local('usize')} = =#{local('usize')}")
        end
        if ln.match?(/\A\t\d+: \{/)
          @out << ln << "\t\tAPPROX 0;\n"
          @approx = false
        elsif ln.start_with?("\t\t")
          statement(text.sub(/;\z/, ''), ln)
        else
          @out << ln
        end
      end
      text = @out.join
      first = text.index(/^\t\d+: \{/)
      text[0...first] + @lets.join + text[first..]
    end

    def steps(place) = MonomirRecursive.steps(place, @types, @locals, @params)

    def family(ty) = MonomirRecursive.family(ty, @types)

    def local(ty)
      name = "var#{@next_local += 1}"
      @locals[name] = ty
      @lets << "\tlet #{name}: #{ty};\n"
      name
    end

    def approx(yes)
      return if @approx == yes
      @out << "\t\tAPPROX #{yes ? 1 : 0};\n"
      @approx = yes
    end

    def emit(text) = @out << "\t\t#{text};\n"

    def call(kind, dest, params, ret, args)
      name = (@synthetic[[kind, params, ret]] ||= MonomirStd.synthetic(kind, params, ret))
      n = (@next_block += 1)
      approx(true)
      @out << "\t\tCALL #{dest} = #{name}(#{args.map { |a| "#{a}, " }.join}) goto #{n} else #{n}\n\t}\n\t#{n}: {\n"
      @approx = nil
      approx(false)
    end

    def holds_references?(ty) = MonomirStd.borrowing?(ty, @types)

    # Whether the statement's uses of a family's values are of parts, or through references.
    def approximate?(text)
      MonomirRecursive.places(text).any? { |p| inside, reached, = steps(p); inside || reached }
    end

    # OPERAND, or a local that its value is moved to when it is a part.
    def operand(op)
      op = op.strip
      return op unless op.match?(/\A(?:\(|var|arg)/)
      inside, _, ty = steps(op)
      return op unless inside
      to = local(ty)
      take(to, op, ty)
      to
    end

    # The part SRC, of type TY, into the place TO. A move is a use of it that no loan may outlive.
    def take(to, src, ty)
      approx(true)
      return emit("ASSIGN #{to} = =#{src}") if copy_type?(ty, @types) || type_size_align(ty, @types)[0] == 0
      ref = local("&mut #{ty}")
      emit("ASSIGN #{ref} = &mut #{src}")
      call(TAKE, to, ["&mut #{ty}"], ty, [ref])
    end

    def store(place, ty, value)
      ref = local("&mut #{ty}")
      approx(true)
      emit("ASSIGN #{ref} = &mut #{place}")
      call(JOIN, local('()'), ["&mut #{ty}", ty], '()', [ref, value])
    end

    def statement(text, line)
      case text
      when /\ADROP (.+?)(?: SHALLOW\b.*)?(?: IF df\d+)?\z/
        inside, _, ty = steps($1)
        return if inside || family(ty)
      when /\AASSIGN (.+?) = (.+)\z/
        return assign($1.strip, $2.strip, line)
      when /\ACALL (.+?) = (\S+?)\((.*)\)( goto .*)\z/
        dest = $1.strip
        rest = [$2, $3, $4]
        if rest[0] !~ /\A"/
          args = split_top(rest[1]).map { |a| operand(a) }
          inside, reached, ty = steps(dest)
          return call(UNKNOWN, local('()'), [], '()', []) if (inside || reached) && (family(ty) || holds_references?(ty))
          approx(approximate?(text) || args.any? { |a| a.match?(/\A(?:var|arg)\d+\z/) && family(pointee(steps(a)[2])) })
          @out << "\t\tCALL #{dest} = #{rest[0]}(#{args.map { |a| "#{a}, " }.join})#{rest[2]}\n"
          return
        end
      when /\ASCOPEEND/
        approx(false)
        @out << line
        return
      end
      approx(approximate?(text))
      @out << line
    end

    def pointee(ty) = ty.start_with?('&') ? ty.sub(/\A&(?:mut |move )?\s*/, '') : ''

    def assign(place, rhs, line)
      inside, reached, ty = steps(place)
      weak = (inside || reached) && (family(ty) || holds_references?(ty))
      if rhs =~ /\A&mut (.+)\z/
        # A `&mut` to a part that holds references would replace the one that stands for every node's.
        part, _, to = steps($1)
        return call(UNKNOWN, local('()'), [], '()', []) if part && !family(to) && holds_references?(to)
      end
      args = case rhs
             when /\A\{(.*)\}: ?(.+)\z/ then [$1, $2]
             when /\AENUM (\S+) (\d+) \{(.*)\}\z/ then [$3, $1, $2]
             end
      if args && family(args[1])
        values = split_top(args[0]).map { |a| operand(a) }
        made = args[2] ? @types[args[1]][:fields][args[2].to_i][:type].strip : args[1]
        to = weak || place !~ /\A(?:(?:var|arg)\d+|RETURN)\z/ ? local(ty) : place
        kinds = @types[made] ? @types[made][:fields].take(values.length).map { |f| f[:type].strip } : []
        offs = @types[made] ? @types[made][:fields].take(values.length).map { |f| f[:off] } : []
        call("#{LINK} #{offs.join(' ')}", to, kinds, args[1], values)
        return if to == place
        return weak ? store(place, ty, to) : emit("ASSIGN #{place} = =#{to}")
      end
      if args || rhs.match?(/\A[(\[]/) && !rhs.start_with?('(*')
        # The operands of another aggregate.
        open, close = args ? ['{', '}'] : [rhs[0], rhs[-1]]
        body = rhs[rhs.index(open) + 1...rhs.rindex(close)]
        moved = split_top(body).map { |a| operand(a) }
        rhs = "#{rhs[0..rhs.index(open)]} #{moved.map { |a| "#{a}, " }.join}#{rhs[rhs.rindex(close)..]}"
      end
      if weak
        value = rhs[/\A=((?:var|arg)\d+)\z/, 1]
        unless value
          value = local(ty)
          assign(value, rhs, "\t\tASSIGN #{value} = #{rhs};\n")
        end
        return store(place, ty, value)
      end
      if rhs =~ /\A=(.+)\z/ && steps($1)[0] && !copy_type?(ty, @types)
        src = $1
        to = place.match?(/\A(?:var|arg)\d+\z/) ? place : local(ty)
        take(to, src, ty)
        emit("ASSIGN #{place} = =#{to}") if to != place
        return
      end
      approx(approximate?("#{place} = #{rhs}"))
      @out << "\t\tASSIGN #{place} = #{rhs};\n"
    end
  end

  # The summaries of LINK, JOIN and TAKE, called NAME, or nil for another PATH. (UNKNOWN has none: its caller is refused.)
  def summary(name, path, params, ret, types)
    std = MonomirStd
    case path
    when /\A#{LINK}(.*)\z/
      offs = $1.split.map(&:to_i)
      return nil unless std.bytes_known?(ret, types)
      args = ["(init #{rust_type_to_pathb(ret, types)})"]
      clauses = []
      from = Hash.new { |h, k| h[k] = [] }
      params.each_with_index do |t, i|
        form, more = std.arg_form(t, i + 1, types, stored: true)
        srcs = form && std.sources_in(t, i + 1, types)
        refs = srcs && std.spots(t, types)
        return nil unless refs
        args << form
        clauses.concat(more)
        base = family(t, types) ? 0 : offs[i]
        refs.each_with_index { |(o, _), j| from[base + o] << srcs[j] }
      end
      held = std.spots(ret, types)
      return nil unless held
      held.each do |o, _|
        from[o] << '(null)' if from[o].empty?
        from[o].each { |src| clauses << "(into 0 #{o} #{src})" }
      end
      std.form(name, 'void', clauses, args)
    when JOIN
      held = std.spots(params[1], types)
      srcs = std.sources_in(params[1], 1, types)
      to, kept = std.arg_form(params[0], 0, types)
      value, more = std.arg_form(params[1], 1, types, stored: true)
      return nil unless held && to && value && srcs && (held.empty? || srcs.length == held.length)
      std.form(name, 'void', kept + more + held.each_with_index.map { |(o, _), j| "(into 0 #{o} #{srcs[j]})" }, [to, value])
    when TAKE
      from, kept = std.arg_form(params[0], ret.start_with?('&') ? 0 : 1, types)
      held = std.spots(ret, types)
      return nil unless from && held && std.bytes_known?(ret, types)
      return std.form(name, rust_type_to_pathb(ret, types), kept + ['(loaded 0 0 exact)'], [from]) if ret.start_with?('&')
      std.form(name, 'void', kept + held.map { |o, _| "(into 0 #{o} (loaded 1 #{o} exact))" }, ["(init #{rust_type_to_pathb(ret, types)})", from])
    end
  end
end
