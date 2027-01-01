#!/usr/bin/env ruby
# Translate the functions of a Rust program to pure Lean definitions, through mrustc's monomir dump
# (docs/notes/mrustc-lean.md). The program is borrow-checked first (scripts/mrustc-borrowck.rb): the translation
# of `&mut` is only right for a program the checker accepts.
#   scripts/mrustc-to-lean.rb prog.rs [-o out.lean] [--namespace NAME]
#   scripts/mrustc-to-lean.rb --mir prog.mir [-o out.lean] [--namespace NAME]   # a dump that was checked already
# Exit status: 0 written, 1 a borrow error, 3 the checker refused the program, 4 a tool failed.
# A function outside the supported subset is left out, with a comment that says why; so is each caller of it.

require "set"
require "tmpdir"
require_relative "lean-cfg"
require_relative "mrustc-mir"
require_relative "mrustc-lean-loans"

module MrustcLean
  INTS = {
    "u8" => ["UInt8", 8, false], "u16" => ["UInt16", 16, false], "u32" => ["UInt32", 32, false],
    "u64" => ["UInt64", 64, false], "usize" => ["USize", nil, false],
    "i8" => ["Int8", 8, true], "i16" => ["Int16", 16, true], "i32" => ["Int32", 32, true],
    "i64" => ["Int64", 64, true], "isize" => ["ISize", nil, true]
  }.freeze

  # Why a function is not translated.
  class Refused < StandardError; end

  def self.refuse(why)
    raise Refused, why
  end

  # One function of the program, as Lean text.
  class Translator
    def initialize(dump, fn, done, structs)
      @dump = dump
      @fn = fn
      @done = done        # symbol => translated Fn
      @structs = structs  # type symbol => Lean name, filled as types are used
      @alias = {}         # reference local => the place it points to (on the path being emitted, in path mode)
      @may = {}           # reference local => every place it may point to, for the loan check
      @pending = []       # borrows given out by a call that returns a reference, not yet given back
      @fresh = 0
    end

    # --- types -------------------------------------------------------------------------------------------------

    def ref_parts(ty)
      m = ty.match(/\A&(mut )?(.+)\z/)
      m && [m[1] ? :mut : :shared, m[2]]
    end

    def unit?(ty)
      ty == "()"
    end

    def lean_type(ty)
      return INTS[ty][0] if INTS[ty]
      return "Bool" if ty == "bool"
      return "Unit" if unit?(ty)
      return "(" + field_types(ty).map { |p| lean_type(p) }.join(" × ") + ")" if tuple_type?(ty)
      if @dump.types.key?(ty)
        fields = @dump.types[ty] or MrustcLean.refuse("the type #{type_path(ty)} is an enum or a union")
        path = type_path(ty)
        if path.start_with?("bin::") && !fields.empty?
          fields.each { |f| lean_type(f) }
          return (@structs[ty] ||= path.sub("bin::", "").gsub("::", "."))
        end
      end
      MrustcLean.refuse("the type #{ty} is outside the subset")
    end

    # ZRG1cD3bin4Pair0g: the path of a type of the program, from mrustc's mangling of it.
    def type_path(sym)
      m = sym.match(/\AZRG\d+c[A-Z](\d+)/) or return sym
      rest = sym[(m.begin(1))..]
      parts = []
      while (n = rest.match(/\A[A-Z]?(\d+)/))
        len = n[1].to_i
        body = rest[n[0].size, len]
        break if body.nil? || body.size < len
        parts << body
        rest = rest[(n[0].size + len)..]
        break if rest.start_with?("0g") || parts.size > 8
      end
      parts.join("::")
    end

    # Whether reading a value of this type by value moves it out of its place.
    def moves?(ty)
      return false if INTS[ty] || ty == "bool" || unit?(ty) || ref_parts(ty)&.first == :shared
      return field_types(ty).any? { |f| moves?(f) } if tuple_type?(ty)
      !@dump.copy.include?(ty)
    end

    # Whether dropping a value of this type runs code of the program: an `impl Drop` for it or for a field.
    def drop_impl?(ty)
      return false if INTS[ty] || ty == "bool" || unit?(ty)
      if !tuple_type?(ty) && @dump.types[ty]
        name = type_path(ty).sub(/\Abin::/, "")
        return true if @dump.paths.each_value.any? { |p| p.include?("Drop") && p.include?("::#{name}") }
      end
      field_types(ty).any? { |f| drop_impl?(f) }
    end

    # A tuple: written out, or by the name mrustc gives its record.
    def tuple_type?(ty)
      return (@dump.types[ty] || []).size >= 2 if ty.start_with?("ZRTT")
      ty.start_with?("(") && ty.end_with?(")") && MrustcLean.split_top(ty[1..-2]).size >= 2
    end

    def field_types(ty)
      return MrustcLean.split_top(ty[1..-2]) if tuple_type?(ty) && ty.start_with?("(")
      @dump.types[ty] or MrustcLean.refuse("a field of #{ty}")
    end

    # --- places ------------------------------------------------------------------------------------------------

    # A place of the dump as [root, [field, ...]] over value roots: a reference is followed to what it points to
    # (a parameter `argN: &mut T` is the value of type T that the function returns again).
    def place(text)
      s = text.strip
      fields = []
      loop do
        if (m = s.match(/\A(.*)\.(\d+)\z/))
          fields.unshift(m[2].to_i)
          s = m[1].strip
        elsif s.start_with?("(*") && s.end_with?(")")
          inner = place_ref(s[2..-2])
          return [inner[0], inner[1] + fields]
        elsif s.match?(/\A(var\d+|arg\d+|RETURN)\z/)
          MrustcLean.refuse("the reference #{s} is used as a value") if ref_parts(root_decl_type(s))
          return [s, fields]
        else
          MrustcLean.refuse("the place #{text}")
        end
      end
    end

    # The place a reference-valued place points to.
    def place_ref(text)
      s = text.strip
      if s.match?(/\Aarg\d+\z/)
        ref_parts(root_decl_type(s)) or MrustcLean.refuse("a deref of #{s}, which is no reference")
        return [s, []]
      end
      @alias[s] or MrustcLean.refuse("a deref of #{s}, a reference this translation does not follow")
    end

    # Every place a place text may name, for the loan check.
    def places(text)
      s = text.strip
      fields = []
      loop do
        if (m = s.match(/\A(.*)\.(\d+)\z/))
          fields.unshift(m[2].to_i)
          s = m[1].strip
        elsif s.start_with?("(*") && s.end_with?(")")
          return ref_places(s[2..-2]).map { |r, f| [r, f + fields] }
        else
          return [[s, fields]]
        end
      end
    end

    def ref_places(text)
      s = text.strip
      return [place_ref(s)] if s.match?(/\Aarg\d+\z/)

      @may[s] or MrustcLean.refuse("a deref of #{s}, a reference this translation does not follow")
    end

    def root_decl_type(root)
      return @fn.ret if root == "RETURN"
      return @fn.params[root[3..].to_i] if root.start_with?("arg")
      @fn.locals[root] or MrustcLean.refuse("the local #{root} has no declaration")
    end

    # The type of the value a root holds (for a reference parameter, what it points to).
    def root_type(root)
      ty = root_decl_type(root)
      (r = ref_parts(ty)) ? r[1] : ty
    end

    def place_type(pl)
      pl[1].inject(root_type(pl[0])) { |ty, f| field_types(ty)[f] or MrustcLean.refuse("field #{f} of #{ty}") }
    end

    def lean_root(root)
      root == "RETURN" ? "ret" : root
    end

    # The Lean name of a field of a struct: the Rust name when the HIR dump gave it, else its position.
    def field_name(ty, idx)
      names = @dump.field_names[type_path(ty).sub(/\Abin::/, "")]
      name = names && names.size == @dump.types[ty].size && names[idx]
      return "f#{idx}" unless name
      name.match?(/\A[a-z_]\w*\z/) && !LEAN_WORDS.include?(name) ? name : "«#{name}»"
    end

    LEAN_WORDS = %w[at by do else end from fun have if in let match mut open show then where with for return
                    def theorem structure class instance namespace section import export local private
                    protected partial unsafe macro syntax notation deriving extends Type Prop Sort].to_set.freeze

    # Reading a place.
    def read(pl)
      ty = root_type(pl[0])
      return "()" if unit?(place_type(pl))
      expr = lean_root(pl[0])
      pl[1].each do |f|
        expr = tuple_type?(ty) ? tuple_get(expr, ty, f) : "#{expr}.#{field_name(ty, f)}"
        ty = field_types(ty)[f]
      end
      expr
    end

    def tuple_get(expr, ty, idx)
      n = field_types(ty).size
      # (a, b, c) is a × (b × c)
      path = ".2" * idx + (idx == n - 1 ? "" : ".1")
      "#{expr}#{path}"
    end

    # Lean statements that write `value` to a place.
    def write(pl, value)
      return [] if unit?(place_type(pl))
      root = lean_root(pl[0])
      return ["let #{root} := #{value}"] if pl[1].empty?
      ["let #{root} := #{updated(root, root_type(pl[0]), pl[1], value)}"]
    end

    def updated(expr, ty, fields, value)
      return value if fields.empty?
      f = fields[0]
      fts = field_types(ty)
      if tuple_type?(ty)
        parts = fts.each_index.map do |k|
          k == f ? updated(tuple_get(expr, ty, k), fts[k], fields[1..], value) : tuple_get(expr, ty, k)
        end
        "(#{parts.join(', ')})"
      else
        n = field_name(ty, f)
        "{ #{expr} with #{n} := #{updated("#{expr}.#{n}", fts[f], fields[1..], value)} }"
      end
    end

    # --- operands and rvalues ----------------------------------------------------------------------------------

    def const(text)
      if (m = text.match(/\A([-+]?)(\d+) (\w+)\z/)) && INTS[m[3]]
        return ["(#{m[1] == '-' ? '-' : ''}#{m[2]} : #{INTS[m[3]][0]})", m[3]]
      end
      return ["true", "bool"] if text == "true"
      return ["false", "bool"] if text == "false"
      return ["()", "()"] if text.match?(/\A\(\s*\)\z/)
      nil
    end

    # An operand: [Lean expression, Rust type].
    def operand(text)
      s = text.strip
      s = s[1..].strip if s.start_with?("=")
      c = const(s)
      return c if c
      pl = place(s)
      [read(pl), place_type(pl)]
    end

    def int_info(ty)
      INTS[ty] or MrustcLean.refuse("arithmetic on #{ty}")
    end

    # A binary operator: [statements before, expression, type].
    def binop(op, l, r)
      le, lt = operand(l)
      re, = operand(r)
      case op
      when "<", "<=", ">", ">="
        int_info(lt)
        [[], "decide (#{le} #{op} #{re})", "bool"]
      when "==" then [[], "(#{le} == #{re})", "bool"]
      when "!=" then [[], "(#{le} != #{re})", "bool"]
      when "+", "-", "*"
        int_info(lt)
        [[], "#{le} #{op} #{re}", lt]
      when "/", "%"
        lean, _, signed = int_info(lt)
        @fresh += 1
        name = "q#{@fresh}"
        fn = op == "/" ? "div" : "rem"
        call = signed ? "Rust.s#{fn} #{lean}.minValue #{paren(le)} #{paren(re)}" : "Rust.u#{fn} #{paren(le)} #{paren(re)}"
        [["let #{name} ← #{call}"], name, lt]
      when "&", "|", "^"
        if lt == "bool"
          lean_op = { "&" => "&&", "|" => "||", "^" => "!=" }[op]
          [[], "(#{le} #{lean_op} #{re})", lt]
        else
          int_info(lt)
          [[], "#{le} #{op * 3} #{re}", lt]
        end
      else
        MrustcLean.refuse("the operator #{op}")
      end
    end

    def cast(src, to)
      e, from = operand(src)
      return [e, to] if from == to
      lean_to, = int_info(to)
      if from == "bool"
        return ["(if #{e} then (1 : #{lean_to}) else 0)", to]
      end
      # Rust's `as` between integers: to the width of the target first (keeping the value where it fits, by zero or
      # sign extension as the source has it), then the same bits read as the target.
      _, from_bits, from_signed = int_info(from)
      _, to_bits, to_signed = int_info(to)
      e = paren(e)
      if from_bits != to_bits
        width = to_bits ? "Int#{to_bits}" : "Size"
        e = "#{e}.to#{from_signed ? (to_bits ? '' : 'I') : 'U'}#{width}"
      end
      e = "#{e}.to#{lean_to}" if from_signed != to_signed
      [e, to]
    end

    # --- statements --------------------------------------------------------------------------------------------

    # Find every reference local and the place it points to. A reference local is assigned once, with a borrow, a
    # reborrow, or a copy of another reference.
    def find_aliases
      assigns = Hash.new { |h, k| h[k] = [] }
      @fn.blocks.each_value do |b|
        b.stmts.each do |s|
          m = s.match(/\AASSIGN (var\d+) = (.+);\z/) or next
          assigns[m[1]] << m[2] if @fn.locals[m[1]] && ref_parts(@fn.locals[m[1]])
        end
        if (m = b.term&.match(/\ACALL (var\d+) = /)) && @fn.locals[m[1]] && ref_parts(@fn.locals[m[1]])
          MrustcLean.refuse("the call result #{m[1]} is a reference")
        end
      end
      pending = assigns.keys
      until pending.empty?
        progress = false
        pending.dup.each do |v|
          MrustcLean.refuse("the reference #{v} is assigned more than once") if assigns[v].size != 1
          rhs = assigns[v][0]
          target =
            begin
              if (m = rhs.match(/\A&(?:mut )?(.+)\z/))
                place(m[1])
              elsif (m = rhs.match(/\A=?\s*(var\d+|arg\d+)\z/))
                place_ref(m[1])
              else
                MrustcLean.refuse("the reference #{v} = #{rhs}")
              end
            rescue Refused => e
              raise unless e.message.include?("does not follow")
              nil
            end
          next unless target
          @alias[v] = target
          pending.delete(v)
          progress = true
        end
        MrustcLean.refuse("references that point to each other: #{pending.join(' ')}") unless progress
      end
    end

    def ref_local?(name)
      ty = name == "RETURN" ? @fn.ret : @fn.locals[name]
      ty && ref_parts(ty) ? true : false
    end

    # Targets depend on the path in a function that returns a reference or calls one that does.
    def path_mode?
      return true if ref_parts(@fn.ret)

      @fn.blocks.each_value.any? do |b|
        next false unless (m = b.term&.match(/\ACALL (var\d+) = /))

        ref_local?(m[1])
      end
    end

    # Every place each reference local may point to: the union over all its assignments, by fixpoint.
    def find_may_aliases
      loop do
        changed = false
        add = lambda do |dst, targets|
          now = (@may[dst] || []) | targets
          changed = true if now != @may[dst] && !now.empty?
          @may[dst] = now unless now.empty?
        end
        @fn.blocks.each_value do |b|
          b.stmts.each do |s|
            m = s.match(/\AASSIGN (var\d+|RETURN) = (.+);\z/) or next
            next unless ref_local?(m[1])

            rhs = m[2]
            targets =
              if (r = rhs.match(/\A&(?:mut )?(.+)\z/)) then places_or_none(r[1])
              elsif (r = rhs.match(/\A=?\s*(var\d+|arg\d+)\z/)) then r[1].start_with?("arg") ? [place_ref(r[1])] : (@may[r[1]] || [])
              else MrustcLean.refuse("the reference #{m[1]} = #{rhs}")
              end
            add.call(m[1], targets)
          end
          next unless (m = b.term&.match(/\ACALL (var\d+) = /)) && ref_local?(m[1])

          # The result borrows from every reference argument.
          _, _, args, = call_parts(b.term)
          targets = args.flat_map do |a|
            a = a.sub(/\A=/, "").strip
            ty = operand_decl_type(a)
            next [] unless ty && ref_parts(ty)

            a.start_with?("arg") ? [place_ref(a)] : (@may[a] || [])
          end
          add.call(m[1], targets.empty? ? [] : targets)
        end
        break unless changed
      end
    end

    def places_or_none(text)
      places(text)
    rescue Refused => e
      raise unless e.message.include?("does not follow")

      []
    end

    def statement_check(s)
      return if s.match?(/\A(SCOPEEND|SETFLAG|TWOPHASE)\b/)

      if (m = s.match(/\ADROP (\S+)(?: IF \w+)?;\z/))
        ty = operand_decl_type(m[1]) or MrustcLean.refuse("the statement #{s}")
        return if ref_parts(ty)

        MrustcLean.refuse("the statement #{s}") if s.include?(" IF ")
        lean_type(ty)
        MrustcLean.refuse("a drop of #{ty}, which has a Drop of its own") if drop_impl?(ty)
        return
      end
      s.start_with?("ASSIGN ") or MrustcLean.refuse("the statement #{s[/\A\w+/]}")
    end

    # Path mode: no definitions of their own for blocks, so no loops, and every block is emitted where it is reached.
    def analyse_paths
      succ = {}
      work = [0]
      until work.empty?
        id = work.pop
        next if succ.key?(id)

        b = @fn.blocks[id] or MrustcLean.refuse("no block #{id}")
        b.stmts.each { |s| statement_check(s) }
        succ[id] =
          case b.term
          when /\AGOTO (\d+)\z/ then [$1.to_i]
          when /\AIF .+ goto (\d+) else (\d+)\z/ then [$1.to_i, $2.to_i]
          when /\ACALL /
            _, sym, _, nxt = call_parts(b.term)
            diverges?(sym) ? [] : [nxt]
          when "RETURN", "DIVERGE" then []
          else MrustcLean.refuse("the terminator #{b.term.to_s[/\A\w+/]}")
          end
        work.concat(succ[id])
      end
      MrustcLean.refuse("a loop in a function that returns a reference or calls one that does") unless LeanCfg.loop_heads(succ).empty?
      @joins = Set.new
      @entry_loop = false
      @emitted = 0
    end

    # Give a borrow back: first what borrows from it, then the values of the arguments it was made from.
    def give_back(entry)
      out = []
      @pending.select { |e| e[:targets].any? { |r, _| r == entry[:ref] } }.each { |e| out.concat(give_back(e)) }
      return out unless @pending.delete(entry)

      @fresh += 1
      names = entry[:targets].each_index.map { |k| "gave#{@fresh}_#{k}" }
      pat = names.size == 1 ? names[0] : "(#{names.join(', ')})"
      out << "let #{pat} := #{entry[:back]} #{entry[:ref]}"
      entry[:targets].zip(names).each { |t, n| out.concat(write(t, n)) }
      out
    end

    # The borrows that an access to these roots ends.
    def end_borrows(roots)
      @pending.select { |e| e[:targets].any? { |r, _| roots.include?(r) } }.flat_map { |e| give_back(e) }
    end

    def give_all_back
      out = []
      out.concat(give_back(@pending.last)) until @pending.empty?
      out
    end

    # The value roots a place text reads or writes.
    def stmt_effects(text)
      uses = Set.new
      defs = Set.new
      if (m = text.match(/\AASSIGN (.+?) = (.+);\z/))
        dst = m[1]
        rhs = m[2]
        if (l = @fn.locals[dst]) && ref_parts(l)
          return [uses, defs]
        end
        rvalue_places(rhs).each { |p| uses << place(p)[0] }
        pl = place(dst)
        unless unit?(place_type(pl))
          defs << pl[0]
          uses << pl[0] unless pl[1].empty?
        end
      end
      [uses, defs]
    end

    def rvalue_places(rhs)
      s = rhs.strip
      return [] if const(s) || const(s.sub(/\A=/, "").strip)
      if (m = s.match(/\ABINOP (.+?) (==|!=|<=|>=|<<|>>|[-+*\/%&|^<>]) (.+)\z/))
        return [m[1], m[3]].reject { |o| const(o.strip) }
      end
      if (m = s.match(/\AUNIOP (!|-) (.+)\z/))
        return [m[2]]
      end
      if (m = s.match(/\ACAST (.+) as (.+)\z/))
        return const(m[1].strip) ? [] : [m[1]]
      end
      if (m = s.match(/\A\{(.*)\}: (\S+)\z/)) || (m = s.match(/\A\((.*)\)\z/))
        return MrustcLean.split_top(m[1]).reject { |o| const(o) }
      end
      [s.sub(/\A=/, "").strip]
    end

    def call_parts(term)
      m = term.match(/\ACALL (.+?) = (\S+?)\((.*)\) goto (\d+) else (\d+)\z/) or MrustcLean.refuse("the call #{term}")
      [m[1], m[2], MrustcLean.split_top(m[3]), m[4].to_i]
    end

    # What a block's terminator reads and writes, and where it goes on.
    def term_effects(b)
      uses = Set.new
      defs = Set.new
      t = b.term
      succ = []
      case t
      when /\AGOTO (\d+)\z/ then succ = [$1.to_i]
      when /\AIF (.+) goto (\d+) else (\d+)\z/
        uses << place($1)[0]
        succ = [$2.to_i, $3.to_i]
      when /\ACALL /
        dst, sym, args, nxt = call_parts(t)
        succ = [nxt] unless diverges?(sym)
        args.each do |a|
          next if const(a)
          a = a.sub(/\A=/, "").strip
          ty = operand_decl_type(a)
          if ty && ref_parts(ty)
            pl = place_ref(a)
            uses << pl[0]
            defs << pl[0] if ref_parts(ty)[0] == :mut
          else
            uses << place(a)[0]
          end
        end
        pl = place(dst)
        unless unit?(place_type(pl))
          defs << pl[0]
          uses << pl[0] unless pl[1].empty?
        end
      when "RETURN"
        uses << "RETURN" unless unit?(@fn.ret)
        mut_params.each { |a| uses << a }
      when "DIVERGE" then nil
      else MrustcLean.refuse("the terminator #{t.to_s[/\A\w+/]}")
      end
      [uses, defs, succ]
    end

    def operand_decl_type(a)
      a.match?(/\A(var\d+|arg\d+)\z/) ? root_decl_type(a) : nil
    end

    def mut_params
      @fn.params.each_index.select { |k| (r = ref_parts(@fn.params[k])) && r[0] == :mut }.map { |k| "arg#{k}" }
    end

    def callee_path(sym)
      @dump.paths[sym].to_s
    end

    def diverges?(sym)
      callee_path(sym).match?(/\bpanicking::(panic|panic_fmt|panic_bounds_check|panic_nounwind|panic_const)/)
    end

    # --- the control-flow graph --------------------------------------------------------------------------------

    def analyse
      @reach = []
      @succ = {}
      @use = {}
      @def = {}
      work = [0]
      until work.empty?
        id = work.pop
        next if @succ.key?(id)
        b = @fn.blocks[id] or MrustcLean.refuse("no block #{id}")
        uses = Set.new
        defs = Set.new
        b.stmts.each do |s|
          statement_check(s)
          next unless s.start_with?("ASSIGN ")

          u, d = stmt_effects(s)
          u.each { |r| uses << r unless defs.include?(r) }
          defs.merge(d)
        end
        tu, td, succ = term_effects(b)
        tu.each { |r| uses << r unless defs.include?(r) }
        defs.merge(td)
        @use[id] = uses
        @def[id] = defs
        @succ[id] = succ
        @reach << id
        work.concat(succ)
      end
      @live = LeanCfg.liveness(@reach, @succ, @use, @def)
      @joins = LeanCfg.joins(@reach, @succ, find_back_edges)
      @entry_loop = find_back_edges.include?(0)
    end

    def find_back_edges
      @back ||= LeanCfg.loop_heads(@succ)
    end

    def block_params(id)
      roots = @live[id].to_a
      (id == 0 ? [] : roots).sort_by { |r| [r.start_with?("arg") ? 0 : (r == "RETURN" ? 2 : 1), r[/\d+/].to_i] }
    end

    def block_name(id)
      "#{@fn.lean}.#{find_back_edges.include?(id) ? 'loop' : 'join'}#{id}"
    end

    def result_type
      muts = mut_params.map { |a| lean_type(root_type(a)) }
      if (r = ref_parts(@fn.ret))
        value = lean_type(r[1])
        return "Rust.Result #{paren_type(value)}" if r[0] == :shared

        MrustcLean.refuse("a &mut result with no &mut parameter") if muts.empty?
        return "Rust.Result (#{value} × (#{value} → #{muts.join(' × ')}))"
      end
      parts = [lean_type(@fn.ret)] + muts
      "Rust.Result #{parts.size == 1 ? paren_type(parts[0]) : "(#{parts.join(' × ')})"}"
    end

    def paren_type(t)
      t.include?(" ") && !t.start_with?("(") ? "(#{t})" : t
    end

    # --- emission ----------------------------------------------------------------------------------------------

    def goto(id)
      return emit_block(id) unless @joins.include?(id) || (id == 0 && @entry_loop)
      return [@fn.lean + @fn.params.each_index.map { |k| " arg#{k}" }.join] if id == 0
      [([block_name(id)] + block_params(id).map { |r| lean_root(r) }).join(" ")]
    end

    def emit_block(id)
      MrustcLean.refuse("too many paths to write out") if @emitted && (@emitted += 1) > 300
      b = @fn.blocks[id]
      out = []
      b.stmts.each { |s| out.concat(emit_stmt(s)) }
      out.concat(emit_term(b))
      out
    end

    # In path mode, follow a reference assignment.
    def bind(dst, rhs)
      @alias[dst] =
        if (m = rhs.match(/\A&(?:mut )?(.+)\z/)) then place(m[1])
        elsif (m = rhs.match(/\A=?\s*(var\d+|arg\d+)\z/)) then place_ref(m[1])
        else MrustcLean.refuse("the reference #{dst} = #{rhs}")
        end
    end

    def emit_stmt(s)
      return [] unless (m = s.match(/\AASSIGN (.+?) = (.+);\z/))
      dst = m[1]
      rhs = m[2].strip
      if ref_local?(dst)
        bind(dst, rhs) if @path
        return []
      end
      ends = @path ? end_borrows((rvalue_places(rhs) + [dst]).map { |x| place(x)[0] }) : []
      pl = place(dst)
      return ends if unit?(place_type(pl))
      pre = []
      value =
        if (m = rhs.match(/\ABINOP (.+?) (==|!=|<=|>=|<<|>>|[-+*\/%&|^<>]) (.+)\z/))
          pre, e, = binop(m[2], m[1], m[3])
          e
        elsif (m = rhs.match(/\AUNIOP (!|-) (.+)\z/))
          e, ty = operand(m[2])
          if m[1] == "-"
            "-#{e}"
          else
            ty == "bool" ? "!#{e}" : "~~~#{e}"
          end
        elsif (m = rhs.match(/\ACAST (.+) as (.+)\z/))
          cast(m[1], m[2])[0]
        elsif (m = rhs.match(/\A\{(.*)\}: (\S+)\z/))
          lean_type(m[2])
          vals = MrustcLean.split_top(m[1]).map { |o| operand(o)[0] }
          "{ #{vals.each_with_index.map { |v, k| "#{field_name(m[2], k)} := #{v}" }.join(', ')} : #{lean_type(m[2])} }"
        elsif (m = rhs.match(/\A\((.+)\)\z/)) && MrustcLean.split_top(m[1]).size >= 2 && !rhs.start_with?("(*")
          "(#{MrustcLean.split_top(m[1]).map { |o| operand(o)[0] }.join(', ')})"
        elsif rhs.match?(/\A[A-Z]{3,}\b/)
          MrustcLean.refuse("the value #{rhs[/\A\w+/]}")
        else
          operand(rhs)[0]
        end
      ends + pre + write(pl, value)
    end

    def emit_term(b)
      t = b.term
      case t
      when /\AGOTO (\d+)\z/ then goto($1.to_i)
      when /\AIF (.+) goto (\d+) else (\d+)\z/
        cond, then_id, else_id = $1, $2.to_i, $3.to_i
        ends = @path ? end_borrows([place(cond)[0]]) : []
        c = operand(cond)[0]
        saved = [@alias.dup, @pending.dup]
        yes = goto(then_id)
        @alias, @pending = saved.map(&:dup)
        no = goto(else_id)
        ends + ["if #{c} then do"] + yes.map { |l| "  #{l}" } + ["else do"] + no.map { |l| "  #{l}" }
      when /\ACALL / then emit_call(t)
      when "RETURN" then emit_return
      when "DIVERGE" then ["Rust.fail .explicit"]
      end
    end

    def tuple(vals)
      vals.size == 1 ? vals[0] : "(#{vals.join(', ')})"
    end

    def emit_return
      r = ref_parts(@fn.ret)
      unless r
        ends = give_all_back
        return ends + ["pure #{tuple([unit?(@fn.ret) ? '()' : 'ret'] + mut_params)}"]
      end

      target = @alias["RETURN"] or MrustcLean.refuse("a returned reference this translation does not follow")
      MrustcLean.refuse("a returned reference to a local") unless target[0].start_with?("arg") || @pending.any? { |e| e[:ref] == target[0] }
      value = read(target)
      if r[0] == :shared
        MrustcLean.refuse("a shared result beside &mut parameters") unless mut_params.empty?
        return ["pure #{paren(value)}"]
      end
      # The backward function: put the new value where the reference points, give back what that came from.
      body = write(target, "given") + give_all_back
      back = (["fun given =>"] + body.map { |l| "#{l};" } + [tuple(mut_params)]).join(" ")
      ["pure (#{value}, #{back})"]
    end

    WRAPPING = { "wrapping_add" => "+", "wrapping_sub" => "-", "wrapping_mul" => "*" }.freeze

    def emit_call(t)
      dst, sym, args, nxt = call_parts(t)
      return ["Rust.fail .explicit"] if diverges?(sym)
      borrows = ref_local?(dst)
      ends = []
      if @path
        # What the call reads or writes is no longer borrowed by an earlier one.
        roots = args.filter_map do |a|
          a = a.sub(/\A=/, "").strip
          next if const(a)

          ty = operand_decl_type(a)
          ty && ref_parts(ty) ? place_ref(a)[0] : place(a)[0]
        end
        roots << place(dst)[0] unless borrows
        ends = end_borrows(roots)
      end
      pl = borrows ? nil : place(dst)
      path = callee_path(sym)
      if (m = path.match(/\A<(\w+)[^>]*>::(wrapping_add|wrapping_sub|wrapping_mul)\z/)) && INTS[m[1]]
        a, b = args.map { |x| operand(x)[0] }
        return ends + write(pl, "#{a} #{WRAPPING[m[2]]} #{b}") + goto(nxt)
      end
      if (m = path.match(/\A<(\w+)[^>]*>::(saturating_add|saturating_sub)\z/)) && INTS[m[1]] && !INTS[m[1]][2]
        a, b = args.map { |x| operand(x)[0] }
        call = m[2] == "saturating_add" ? "Rust.satAdd (-1 : #{INTS[m[1]][0]})" : "Rust.satSub"
        return ends + write(pl, "#{call} #{paren(a)} #{paren(b)}") + goto(nxt)
      end
      callee = @done[sym] or MrustcLean.refuse("a call of #{path.empty? ? sym : path}")
      vals = []
      backs = []
      args.each_with_index do |a, k|
        a = a.sub(/\A=/, "").strip
        r = ref_parts(callee.params[k])
        if r
          const(a) and MrustcLean.refuse("a constant passed as a reference")
          target = place_ref(a)
          vals << paren(read(target))
          backs << target if r[0] == :mut
        else
          vals << paren(operand(a)[0])
        end
      end
      out = ends
      @fresh += 1
      if (r = ref_parts(callee.ret))
        borrows or MrustcLean.refuse("a returned reference kept somewhere else")
        value = dst
        @alias[dst] = [dst, []]
        if r[0] == :shared
          out << "let #{value} ← #{([callee.lean] + vals).join(' ')}"
        else
          back = "back_#{dst}_#{@fresh}"
          out << "let (#{value}, #{back}) ← #{([callee.lean] + vals).join(' ')}"
          @pending << { ref: dst, back: back, targets: backs }
        end
        return out + goto(nxt)
      end
      names = backs.each_index.map { |k| "back#{@fresh}_#{k}" }
      res = unit?(place_type(pl)) ? "_" : "res#{@fresh}"
      pat = names.empty? ? res : "(#{([res] + names).join(', ')})"
      out << "let #{pat} ← #{([callee.lean] + vals).join(' ')}"
      out.concat(write(pl, res)) unless res == "_"
      backs.each_with_index { |target, k| out.concat(write(target, names[k])) }
      out + goto(nxt)
    end

    def paren(e)
      e.match?(/\A[\w.]+\z/) || (e.start_with?("(") && e.end_with?(")")) ? e : "(#{e})"
    end

    def signature
      params = @fn.params.each_with_index.map do |ty, k|
        r = ref_parts(ty)
        " (arg#{k} : #{lean_type(r ? r[1] : ty)})"
      end
      "#{@fn.lean}#{params.join} : #{result_type}"
    end

    # The Lean text of the function: its join points first, then the function.
    def translate
      lean_type((r = ref_parts(@fn.ret)) ? r[1] : @fn.ret)
      @fn.params.each { |ty| lean_type((r = ref_parts(ty)) ? r[1] : ty) }
      @fn.blocks.each_value do |b|
        b.stmts.each do |s|
          if (m = s.match(/\AASSIGN (arg\d+) = /)) && ref_parts(root_decl_type(m[1]))
            MrustcLean.refuse("the reference parameter #{m[1]} is assigned")
          end
        end
      end
      two_phase = @fn.blocks.values.flat_map { |b| b.stmts.filter_map { |s| s[/\ATWOPHASE (var\d+);\z/, 1] } }
      @path = path_mode?
      if @path
        find_may_aliases
        Loans.new(self, @fn, @may, two_phase).check
        analyse_paths
      else
        find_aliases
        @may = @alias.transform_values { |t| [t] }
        Loans.new(self, @fn, @may, two_phase).check
        analyse
      end
      units = {}
      @joins.each do |id|
        params = block_params(id).map { |r| " (#{lean_root(r)} : #{lean_type(root_type(r))})" }
        units[id] = ["#{block_name(id)}#{params.join} : #{result_type}", emit_block(id)]
      end
      units[0] = [signature, emit_block(0)]
      names = units.keys.to_h { |id| [id, id == 0 ? @fn.lean : block_name(id)] }
      LeanCfg.order(units, names, @fn.path.sub('::"bin#"::', ""))
    end
  end

  # The Lean module for a dump.
  def self.translate(mir_text, namespace, hir_text = nil)
    dump = Dump.new(mir_text, hir_text)
    structs = {}
    done = {}
    bodies = []
    skipped = []
    pending = dump.fns.dup
    pending.each { |fn| fn.lean = fn.path.sub('::"bin#"::', "").sub(/<.*\z/, "").gsub("::", ".") }
    # A function is translated after the functions it calls, so repeat until nothing more can be.
    loop do
      progress = false
      pending.dup.each do |fn|
        begin
          text = Translator.new(dump, fn, done, structs).translate
        rescue Refused => e
          fn[:blocks] = fn.blocks
          (@why ||= {})[fn.sym] = e.message
          next
        end
        done[fn.sym] = fn
        bodies << text
        pending.delete(fn)
        progress = true
      end
      break unless progress
    end
    pending.each { |fn| skipped << "-- not translated: #{fn.lean} (#{@why[fn.sym]})" }
    out = +"import RustModel\n\n-- Written by scripts/mrustc-to-lean.rb from mrustc's MIR. Do not edit.\n"
    out << "-- A result is a value, a panic, or divergence (`Rust.Result`, lean/RustModel); integer arithmetic wraps, as in mrustc.\n"
    out << "-- A parameter `&mut T` is a value of type T, and its last value is returned after the result.\n\n"
    out << "namespace #{namespace}\n\n"
    out << "-- A definition keeps the program's locals, used or not.\nset_option linter.unusedVariables false\n\n"
    helper = Translator.new(dump, nil, done, structs)
    structs.each do |sym, name|
      out << "structure #{name} where\n"
      dump.types[sym].each_with_index { |ty, k| out << "  #{helper.field_name(sym, k)} : #{helper.lean_type(ty)}\n" }
      out << "  deriving Repr, DecidableEq\n\n"
    end
    out << bodies.join
    out << skipped.join("\n") << "\n\n" unless skipped.empty?
    out << "end #{namespace}\n"
    [out, done.values.map(&:lean), skipped]
  end
end

if $PROGRAM_NAME == __FILE__
  root = File.expand_path(File.join(File.dirname($0), ".."))
  out_path = nil
  namespace = nil
  mir = nil
  src = nil
  args = ARGV.dup
  until args.empty?
    a = args.shift
    case a
    when "-o" then out_path = args.shift
    when "--namespace" then namespace = args.shift
    when "--mir" then mir = args.shift
    else src = a
    end
  end
  unless mir || src
    warn "usage: scripts/mrustc-to-lean.rb prog.rs [-o out.lean] [--namespace NAME]"
    exit 4
  end
  namespace ||= File.basename(src || mir, ".*").split(/[^A-Za-z0-9]+/).reject(&:empty?).map(&:capitalize).join
  emit = lambda do |text, hir|
    lean, done, skipped = MrustcLean.translate(text, namespace, hir)
    out_path ? File.write(out_path, lean) : print(lean)
    warn "mrustc-to-lean: #{done.size} functions written, #{skipped.size} left out"
  end
  if mir
    hir = File.join(File.dirname(mir), "#{File.basename(mir, '.mir')}_2_hir.rs")
    emit.call(File.read(mir), File.file?(hir) ? File.read(hir) : nil)
    exit 0
  end
  Dir.mktmpdir do |tmp|
    ok = system({ "MRUSTC_BORROWCK_KEEP" => tmp }, File.join(root, "scripts/mrustc-borrowck.rb"), src, out: :err)
    status = $?.exitstatus
    unless ok
      warn "mrustc-to-lean: the borrow checker did not accept #{src} (status #{status})"
      exit status
    end
    emit.call(File.read(File.join(tmp, "prog.mir")), File.read(File.join(tmp, "prog_2_hir.rs")))
  end
end
