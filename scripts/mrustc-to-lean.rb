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

  # "a, b, (c, d), " at depth 0 of (), [], {} and <>.
  def self.split_top(text)
    out = []
    depth = 0
    cur = +""
    text.each_char do |c|
      case c
      when "(", "[", "{", "<" then depth += 1
      when ")", "]", "}", ">" then depth -= 1
      end
      if c == "," && depth == 0
        out << cur.strip
        cur = +""
      else
        cur << c
      end
    end
    out << cur.strip unless cur.strip.empty?
    out
  end

  Fn = Struct.new(:sym, :path, :params, :ret, :locals, :blocks, :lean, keyword_init: true)
  Block = Struct.new(:id, :stmts, :term)

  # The dump: type records, the path of each symbol, and the functions of the program itself.
  class Dump
    attr_reader :types, :paths, :fns, :field_names, :copy

    # `hir` is mrustc's dump of the crate's HIR, or nil: the names of the fields of its structs come from there.
    def initialize(text, hir = nil)
      @field_names = {}
      hir.to_s.scan(/^struct (\w+)\n\{\n((?:    .*\n)*?)\}/) do |name, body|
        @field_names[name] = body.lines.map { |l| l[/(\w+): /, 1] }
      end
      @types = {}
      @copy = Set.new
      @paths = {}
      @fns = []
      lines = text.lines.map(&:chomp)
      i = 0
      pending = nil
      while i < lines.size
        ln = lines[i]
        if (m = ln.match(/\Atype (\S+) \{\z/))
          fields = []
          enum = false
          i += 1
          until lines[i] == "}"
            body = lines[i].strip
            if (f = body.match(/\A(\d+) = (.+);\z/))
              fields << f[2]
            elsif body == "COPY;"
              @copy << m[1]
            elsif !body.match?(/\A(SIZE \d+, ALIGN \d+|COPY);\z/)
              enum = true
            end
            i += 1
          end
          @types[m[1]] = enum ? nil : fields
        elsif (m = ln.match(%r{\A/\* (.*) \*/\z}))
          pending = m[1]
        elsif (m = ln.match(/\Afn (\S+?)\((.*)\): (.+) \{\z/))
          path = pending
          @paths[m[1]] = path if path
          if path&.start_with?('::"bin#"::')
            fn = Fn.new(sym: m[1], path: path, params: MrustcLean.split_top(m[2]), ret: m[3], locals: {}, blocks: {})
            i = read_body(lines, i + 1, fn)
            @fns << fn
            next
          end
        end
        if (m = ln.match(%r{\A\s*CALLEE (\S+?)\(.*/\* (.*) \*/;\z}))
          @paths[m[1]] ||= m[2]
        end
        i += 1
      end
    end

    def read_body(lines, i, fn)
      cur = nil
      until lines[i] == "}"
        ln = lines[i].strip
        if (m = ln.match(/\Alet (var\d+): (.+);\z/))
          fn.locals[m[1]] = m[2]
        elsif (m = ln.match(/\A(\d+): \{\z/))
          cur = Block.new(m[1].to_i, [], nil)
          fn.blocks[cur.id] = cur
        elsif ln == "}"
          cur = nil
        elsif cur
          if (m = ln.match(%r{\ACALLEE (\S+?)\(.*/\* (.*) \*/;\z}))
            @paths[m[1]] ||= m[2]
          elsif ln.match?(/\A(GOTO|IF|CALL|RETURN|DIVERGE|SWITCH|SWITCHVALUE|INCOMPLETE)\b/)
            cur.term = ln
          else
            cur.stmts << ln
          end
        end
        i += 1
      end
      i + 1
    end
  end

  # One function of the program, as Lean text.
  class Translator
    def initialize(dump, fn, done, structs)
      @dump = dump
      @fn = fn
      @done = done        # symbol => translated Fn
      @structs = structs  # type symbol => Lean name, filled as types are used
      @alias = {}         # reference local => the place it points to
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
          next if s.match?(/\A(SCOPEEND|SETFLAG|TWOPHASE)\b/)
          if (m = s.match(/\ADROP (\S+);\z/))
            ty = operand_decl_type(m[1]) or MrustcLean.refuse("the statement #{s}")
            next if ref_parts(ty)
            lean_type(ty)
            MrustcLean.refuse("a drop of #{ty}, which has a Drop of its own") if drop_impl?(ty)
            next
          end
          s.start_with?("ASSIGN ") or MrustcLean.refuse("the statement #{s[/\A\w+/]}")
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
      @live = Hash.new { |h, k| h[k] = Set.new }
      changed = true
      while changed
        changed = false
        @reach.reverse_each do |id|
          out = Set.new
          @succ[id].each { |s| out.merge(@live[s]) }
          now = @use[id] | (out - @def[id])
          if now != @live[id]
            @live[id] = now
            changed = true
          end
        end
      end
      preds = Hash.new(0)
      @reach.each { |id| @succ[id].each { |s| preds[s] += 1 } }
      # A block that is entered from more than one place is a definition of its own; so is each loop header.
      @joins = @reach.select { |id| id != 0 && preds[id] >= 2 }.to_set
      find_back_edges.each { |h| @joins << h unless h == 0 }
      @entry_loop = find_back_edges.include?(0)
    end

    def find_back_edges
      @back ||= begin
        heads = Set.new
        state = {}
        visit = lambda do |id|
          state[id] = :open
          @succ[id].each do |s|
            if state[s] == :open
              heads << s
            elsif state[s].nil?
              visit.call(s)
            end
          end
          state[id] = :done
        end
        visit.call(0)
        heads
      end
    end

    def block_params(id)
      roots = @live[id].to_a
      (id == 0 ? [] : roots).sort_by { |r| [r.start_with?("arg") ? 0 : (r == "RETURN" ? 2 : 1), r[/\d+/].to_i] }
    end

    def block_name(id)
      "#{@fn.lean}.#{find_back_edges.include?(id) ? 'loop' : 'join'}#{id}"
    end

    def result_type
      parts = [lean_type(@fn.ret)] + mut_params.map { |a| lean_type(root_type(a)) }
      "Rust.Result #{parts.size == 1 && !parts[0].include?(' ') ? parts[0] : "(#{parts.join(' × ')})"}"
    end

    # --- emission ----------------------------------------------------------------------------------------------

    def goto(id)
      return emit_block(id) unless @joins.include?(id) || (id == 0 && @entry_loop)
      return [@fn.lean + @fn.params.each_index.map { |k| " arg#{k}" }.join] if id == 0
      [([block_name(id)] + block_params(id).map { |r| lean_root(r) }).join(" ")]
    end

    def emit_block(id)
      b = @fn.blocks[id]
      out = []
      b.stmts.each { |s| out.concat(emit_stmt(s)) }
      out.concat(emit_term(b))
      out
    end

    def emit_stmt(s)
      return [] unless (m = s.match(/\AASSIGN (.+?) = (.+);\z/))
      dst = m[1]
      rhs = m[2].strip
      return [] if (l = @fn.locals[dst]) && ref_parts(l)
      pl = place(dst)
      return [] if unit?(place_type(pl))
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
      pre + write(pl, value)
    end

    def emit_term(b)
      t = b.term
      case t
      when /\AGOTO (\d+)\z/ then goto($1.to_i)
      when /\AIF (.+) goto (\d+) else (\d+)\z/
        c = operand($1)[0]
        yes = goto($2.to_i)
        no = goto($3.to_i)
        ["if #{c} then do"] + yes.map { |l| "  #{l}" } + ["else do"] + no.map { |l| "  #{l}" }
      when /\ACALL / then emit_call(t)
      when "RETURN"
        vals = [unit?(@fn.ret) ? "()" : "ret"] + mut_params
        ["pure #{vals.size == 1 ? vals[0] : "(#{vals.join(', ')})"}"]
      when "DIVERGE" then ["Rust.fail .explicit"]
      end
    end

    WRAPPING = { "wrapping_add" => "+", "wrapping_sub" => "-", "wrapping_mul" => "*" }.freeze

    def emit_call(t)
      dst, sym, args, nxt = call_parts(t)
      return ["Rust.fail .explicit"] if diverges?(sym)
      pl = place(dst)
      path = callee_path(sym)
      if (m = path.match(/\A<(\w+)[^>]*>::(wrapping_add|wrapping_sub|wrapping_mul)\z/)) && INTS[m[1]]
        a, b = args.map { |x| operand(x)[0] }
        return write(pl, "#{a} #{WRAPPING[m[2]]} #{b}") + goto(nxt)
      end
      if (m = path.match(/\A<(\w+)[^>]*>::(saturating_add|saturating_sub)\z/)) && INTS[m[1]] && !INTS[m[1]][2]
        a, b = args.map { |x| operand(x)[0] }
        call = m[2] == "saturating_add" ? "Rust.satAdd (-1 : #{INTS[m[1]][0]})" : "Rust.satSub"
        return write(pl, "#{call} #{paren(a)} #{paren(b)}") + goto(nxt)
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
      out = []
      @fresh += 1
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

    def definition(head, body, recursive, doc = nil)
      text = +""
      text << "/-- `#{doc}` -/\n" if doc
      text << "def #{head} := do\n"
      body.each { |l| text << "  #{l}\n" }
      text << "partial_fixpoint\n" if recursive
      text
    end

    # The Lean text of the function: its join points first, then the function.
    def translate
      lean_type(@fn.ret)
      MrustcLean.refuse("the result is a reference") if ref_parts(@fn.ret)
      @fn.params.each { |ty| lean_type((r = ref_parts(ty)) ? r[1] : ty) }
      @fn.blocks.each_value do |b|
        b.stmts.each do |s|
          if (m = s.match(/\AASSIGN (arg\d+) = /)) && ref_parts(root_decl_type(m[1]))
            MrustcLean.refuse("the reference parameter #{m[1]} is assigned")
          end
        end
      end
      find_aliases
      two_phase = @fn.blocks.values.flat_map { |b| b.stmts.filter_map { |s| s[/\ATWOPHASE (var\d+);\z/, 1] } }
      Loans.new(self, @fn, @alias, two_phase).check
      analyse
      units = {}
      @joins.each do |id|
        params = block_params(id).map { |r| " (#{lean_root(r)} : #{lean_type(root_type(r))})" }
        units[id] = ["#{block_name(id)}#{params.join} : #{result_type}", emit_block(id)]
      end
      units[0] = [signature, emit_block(0)]
      order_units(units)
    end

    # Definitions in dependency order; those that call each other in a cycle go in one `mutual` block.
    def order_units(units)
      name_of = units.keys.to_h { |id| [id, id == 0 ? @fn.lean : block_name(id)] }
      calls = units.to_h do |id, (_, body)|
        [id, units.keys.select { |o| body.any? { |l| l.match?(/(\A|[\s(])#{Regexp.escape(name_of[o])}(\s|\z)/) } }]
      end
      index = {}
      low = {}
      stack = []
      comps = []
      counter = 0
      visit = lambda do |v|
        index[v] = low[v] = (counter += 1)
        stack << v
        calls[v].each do |w|
          if !index[w]
            visit.call(w)
            low[v] = [low[v], low[w]].min
          elsif stack.include?(w)
            low[v] = [low[v], index[w]].min
          end
        end
        if low[v] == index[v]
          comp = []
          loop do
            w = stack.pop
            comp << w
            break if w == v
          end
          comps << comp
        end
      end
      units.keys.sort.reverse_each { |id| visit.call(id) unless index[id] }
      text = +""
      comps.each do |comp|
        comp = comp.sort.reverse
        recursive = comp.size > 1 || calls[comp[0]].include?(comp[0])
        text << "mutual\n" if comp.size > 1
        comp.each do |id|
          doc = id == 0 ? @fn.path.sub('::"bin#"::', "") : nil
          text << definition(units[id][0], units[id][1], recursive, doc) << (comp.size > 1 ? "" : "\n")
        end
        text << "end\n\n" if comp.size > 1
      end
      text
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
