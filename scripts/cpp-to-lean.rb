#!/usr/bin/env ruby
# Translate C++ functions to pure Lean definitions, through Path B's IR (docs/notes/cpp-lean.md). Undefined behaviour
# becomes a failure of the result, so a theorem that a function returns a value also says the run has none.
#   scripts/cpp-to-lean.rb prog.cpp [-o out.lean] [--namespace NAME] [--std STD]
# Exit status: 0 written, 1 the front end refused the program, 4 usage.
# A function outside the supported subset is left out, with a comment that says why; so is each caller of it.
#
# Needs scripts/setup-pathb.sh.

require "set"
require "open3"
require_relative "lean-cfg"
require_relative "../tools/pathb-proof/lib/ir_parse"

module CppLean
  class Refused < StandardError; end

  def self.refuse(why)
    raise Refused, why
  end

  Sym = PathbProof::Sym

  # IR type (PathbProof::Types) as text => [Lean type, bits, signed]
  INTS = [8, 16, 32, 64].flat_map do |w|
    [["s#{w}", ["Int#{w}", w, true]], ["u#{w}", ["UInt#{w}", w, false]]]
  end.to_h.freeze

  COMPARE = { "eq" => "==", "ne" => "!=", "lt" => "<", "le" => "≤", "gt" => ">", "ge" => "≥" }.freeze
  WRAPPING = { "wadd" => "+", "wsub" => "-", "wmul" => "*", "and" => "&&&", "or" => "|||", "xor" => "^^^" }.freeze
  # Signed overflow (NFCXX_IR_OVERFLOW=trap). Below the width of `int` C++ computes in `int` and converts the result,
  # which is defined, so those are wrapping.
  CHECKED = { "cadd" => ["add", "+"], "csub" => ["sub", "-"], "cmul" => ["mul", "*"],
              "nadd" => ["add", "+"], "nsub" => ["sub", "-"], "nmul" => ["mul", "*"] }.freeze

  LEAN_WORDS = %w[at by do else end from fun have if in let match mut open show then where with for return def theorem
                  structure class instance namespace section import export local private protected partial unsafe
                  macro syntax notation deriving extends Type Prop Sort pure ok fail].to_set.freeze

  def self.lean_name(name)
    name.match?(/\A[A-Za-z_]\w*\z/) && !LEAN_WORDS.include?(name) ? name : "«#{name}»"
  end

  # A block of the graph: assignments, then a terminator.
  #   [:let, var, [pre-lines], expr, uses]          var := expr
  #   [:call, var or nil, fn, args, backs, uses]    var, backs... ← fn args...
  #   term: [:goto, id] [:if, var, yes, no] [:return, var or nil] [:fail, what]
  Block = Struct.new(:stmts, :term)

  # A function translated: its Lean name, the parameters that are references the function writes, and its text.
  Done = Struct.new(:lean, :refs, :params, :ret)

  class Translator
    def initialize(fn, lean, done, layout)
      @fn = fn
      @layout = layout
      @lean = lean
      @done = done
      @type = {}        # variable => IR type name ("bool" or a key of INTS)
      @alias = {}       # reference slot, or register that holds an address => the variable
      @blocks = []
      @labels = {}
      @fresh = 0
    end

    # --- types -------------------------------------------------------------------------------------------------

    def lean_type(ty)
      return "Bool" if ty == "bool"
      return "Unit" if ty == "void"

      INTS[ty]&.first or CppLean.refuse("the type #{ty}")
    end

    # A type of the IR (its text, or already parsed) as a key of INTS, "bool" or "void".
    def type_name(node)
      name = parse_type(node).to_s
      lean_type(name)
      name
    end

    def parse_type(node)
      node.is_a?(PathbProof::Types::Type) ? node : PathbProof::Types.parse_type(node, @layout)
    end

    def pointer?(node)
      parse_type(node).is_a?(PathbProof::Types::PtrType)
    end

    def ref_type(node)
      ty = parse_type(node)
      ty.is_a?(PathbProof::Types::PtrType) ? type_name(ty.pointee) : nil
    end

    # --- the parameters ----------------------------------------------------------------------------------------

    # Each parameter with the slot it is stored to first: [register, slot, type, reference?].
    def parameters
      body = @fn[:body]
      refs = body.filter_map { |s| s[1].name if head(s) == "decl" && s[2].to_s == "ref" }.to_set
      # The front end passes a reference on through a temporary of its own: bound once, so another name too.
      @fn[:slots].each_value { |sl| refs << sl[:name] if sl[:name].match?(/\Atmp(\.\d+)?\z/) && pointer?(sl[:ty]) }
      @ref_slots = refs
      @fn[:params].map do |p|
        store = body.find { |s| head(s) == "store" && s[3].to_s == p[:reg] && s[2].is_a?(Sym) }
        CppLean.refuse("the parameter #{p[:name]} is not kept in a variable") unless store
        slot = store[2].name
        if refs.include?(slot)
          ty = ref_type(p[:ty]) or CppLean.refuse("the reference parameter #{p[:name]}")
          [p[:reg], slot, ty, true]
        else
          CppLean.refuse("the pointer parameter #{p[:name]}") if pointer?(p[:ty])
          [p[:reg], slot, type_name(p[:ty]), false]
        end
      end
    end

    def ret_name
      @fn[:ret_type].to_s
    end

    def head(node)
      node.is_a?(Array) && !node.empty? ? node[0].to_s : nil
    end

    def var(name)
      CppLean.lean_name(name)
    end

    def register(reg)
      "t_#{reg.to_s[1..]}"
    end

    # --- lowering to the graph ---------------------------------------------------------------------------------

    def new_block
      @blocks << Block.new([], nil)
      @blocks.size - 1
    end

    def emit(stmt)
      @blocks[@cur].stmts << stmt unless @blocks[@cur].term
    end

    def terminate(term)
      @blocks[@cur].term ||= term
    end

    # Go on in another block; code after a jump goes to a block that nothing reaches.
    def continue_at(id)
      @cur = id
    end

    def label_block(name)
      @labels[name] ||= new_block
    end

    def lower
      @params = parameters
      @params.each do |reg, slot, ty, is_ref|
        @type[var(slot)] = ty
        @alias[slot] = var(slot) if is_ref
        @param_reg ||= {}
        @param_reg[reg] = var(slot)
      end
      @cur = new_block
      stmts(@fn[:body], nil, nil)
      terminate(ret_name == "void" ? [:return, nil] : [:fail, "undefined"])
    end

    def stmts(list, brk, cont)
      list.each { |s| stmt(s, brk, cont) }
    end

    def stmt(s, brk, cont)
      case head(s)
      when "loc", "scope-end", "nonnull" then nil
      when "decl"
        name = s[1].name
        emit([:decl, var(name)]) unless @ref_slots.include?(name) || @params.any? { |_, slot, _, _| slot == name }
      when "store" then store(s)
      when "let" then assign(register(s[1]), s[1], s[2], s[3])
      when "set"
        CppLean.refuse("a reference chosen at run time") if @alias.key?(s[1].to_s)
        value(register(s[1]), @type[register(s[1])], s[2])
      when "block" then stmts(s[1..], brk, cont)
      when "if" then branch(s, brk, cont)
      when "loop" then loop_stmt(s, cont)
      when "switch" then switch(s, cont)
      when "break"
        terminate([:goto, brk || CppLean.refuse("a break outside a loop")])
        continue_at(new_block)
      when "continue"
        terminate([:goto, cont || CppLean.refuse("a continue outside a loop")])
        continue_at(new_block)
      when "goto"
        terminate([:goto, label_block(s[1].to_s)])
        continue_at(new_block)
      when "label"
        id = label_block(s[1].to_s)
        terminate([:goto, id])
        continue_at(id)
      when "return"
        ret(s)
        continue_at(new_block)
      when "eval"
        e = s[1]
        head(e) == "call" ? call(nil, e) : CppLean.refuse("the statement (eval #{head(e)})")
      when "unreachable", "trap"
        terminate([:fail, "undefined"])
        continue_at(new_block)
      else
        CppLean.refuse("the statement #{head(s) || s}")
      end
    end

    def ret(s)
      return terminate([:return, nil]) if s.size < 2

      tmp = "ret_"
      @type[tmp] = type_name(@fn[:ret_type])
      value(tmp, @type[tmp], s[1])
      terminate([:return, tmp])
    end

    # The variable an address stands for.
    def target(node)
      if node.is_a?(Sym)
        CppLean.refuse("the address #{node}") unless node.sigil == "$"
        return @alias[node.name] if @ref_slots.include?(node.name)

        var(node.name)
      else
        @alias[node.to_s] or CppLean.refuse("a pointer that is not a reference")
      end
    end

    def store(s)
      ty, addr, val = s[1], s[2], s[3]
      if addr.is_a?(Sym) && addr.sigil == "$" && @ref_slots.include?(addr.name)
        # Binding a reference: the name of an object.
        return if @param_reg.key?(val.to_s)

        CppLean.refuse("a reference bound twice") if @alias.key?(addr.name)
        @alias[addr.name] = target(val)
        return
      end
      CppLean.refuse("the address of a variable is kept") if pointer?(ty)
      dst = target(addr)
      @type[dst] ||= type_name(ty)
      CppLean.refuse("#{dst} is used with two types") unless @type[dst] == type_name(ty)
      if val.to_s.start_with?("%") && @param_reg.key?(val.to_s)
        return if @param_reg[val.to_s] == dst
      end
      value(dst, @type[dst], val)
    end

    # (let %r T expr)
    def assign(dst, reg, ty, expr)
      if pointer?(ty)
        case head(expr)
        when "load"
          slot = expr[2]
          CppLean.refuse("a pointer that is not a reference") unless slot.is_a?(Sym) && @ref_slots.include?(slot.name)
          @alias[reg.to_s] = @alias[slot.name]
          return
        end
        CppLean.refuse("a pointer value (#{head(expr) || expr})")
      end
      @type[dst] = type_name(ty)
      value(dst, @type[dst], expr)
    end

    # An operand: [Lean expression, type, variables read].
    def operand(node)
      case head(node)
      when "const"
        ty = type_name(node[1])
        return [node[2].to_s == "0" || node[2].to_s == "false" ? "false" : "true", ty, []] if ty == "bool"

        n = Integer(node[2].to_s, 0)
        _, bits, signed = INTS[ty]
        n &= (1 << bits) - 1
        n -= 1 << bits if signed && n >= (1 << (bits - 1))
        ["(#{n} : #{lean_type(ty)})", ty, []]
      when nil
        s = node.to_s
        CppLean.refuse("the operand #{s}") unless s.start_with?("%")
        CppLean.refuse("a pointer value") if @alias.key?(s)
        name = @param_reg[s] || register(s)
        ty = @type[name] or CppLean.refuse("the register #{s} before it is set")
        [name, ty, [name]]
      else
        CppLean.refuse("the operand (#{head(node)} ...)")
      end
    end

    def paren(e)
      e.match?(/\A[\w.«»]+\z/) || (e.start_with?("(") && e.end_with?(")")) ? e : "(#{e})"
    end

    # dst := expr, of type ty.
    def value(dst, ty, expr)
      op = head(expr)
      case op
      when nil, "const"
        e, _, uses = operand(expr)
        emit([:let, dst, [], e, uses])
      when "load"
        CppLean.refuse("a load of a pointer") if pointer?(expr[1])
        src = target(expr[2])
        @type[src] ||= type_name(expr[1])
        CppLean.refuse("#{src} is used with two types") unless @type[src] == type_name(expr[1])
        emit([:let, dst, [], src, [src]])
      when "call" then call(dst, expr)
      when "iconv" then emit([:let, dst, [], *convert(ty, operand(expr[2]))])
      when "not", "cneg", "wneg" then unary(dst, ty, op, expr)
      else binary(dst, ty, op, expr)
      end
    end

    def unary(dst, ty, op, expr)
      e, _, uses = operand(expr[2])
      case op
      when "cneg" then INTS.dig(ty, 1).to_i >= 32 ? checked(dst, "Cxx.neg #{paren(e)}", uses) : emit([:let, dst, [], "-#{paren(e)}", uses])
      when "wneg" then emit([:let, dst, [], "-#{paren(e)}", uses])
      else emit([:let, dst, [], ty == "bool" ? "!#{paren(e)}" : "~~~#{paren(e)}", uses])
      end
    end

    def checked(dst, call, uses)
      emit([:let, dst, ["← #{call}"], nil, uses])
    end

    def binary(dst, ty, op, expr)
      opty = type_name(expr[1])
      a, at, au = operand(expr[2])
      b, bt, bu = operand(expr[3])
      uses = au + bu
      base, sign = op.split(".")
      if COMPARE[base]
        CppLean.refuse("a comparison of #{at} and #{bt}") unless at == bt
        CppLean.refuse("the comparison #{op}") if sign && sign != (INTS.dig(opty, 2) ? "s" : "u")
        rel = COMPARE[base]
        return emit([:let, dst, [], %w[== !=].include?(rel) ? "(#{a} #{rel} #{b})" : "decide (#{a} #{rel} #{b})", uses])
      end
      a = paren(a)
      b = paren(b)
      if WRAPPING[op]
        lean = ty == "bool" ? { "and" => "&&", "or" => "||", "xor" => "!=" }.fetch(op) { CppLean.refuse("#{op} on bool") } : WRAPPING[op]
        return emit([:let, dst, [], "#{a} #{lean} #{b}", uses])
      end
      if CHECKED[op]
        name, sign = CHECKED[op]
        return emit([:let, dst, [], "#{a} #{sign} #{b}", uses]) if INTS.dig(ty, 1).to_i < 32

        return checked(dst, "Cxx.#{name} #{a} #{b}", uses)
      end

      lean, bits, signed = INTS[ty] || CppLean.refuse("#{op} on #{ty}")
      case base
      when "cdiv", "crem", "sdiv", "srem", "udiv", "urem", "div", "rem"
        fn = base.end_with?("div") ? "div" : "rem"
        checked(dst, signed ? "Rust.s#{fn} #{lean}.minValue #{a} #{b}" : "Rust.u#{fn} #{a} #{b}", uses)
      when "cshl", "cshr", "shl", "shr"
        _, _, asigned = INTS[bt] || CppLean.refuse("a shift by #{bt}")
        amount = asigned ? "#{b}.toInt" : "(#{b}.toNat : Int)"
        @fresh += 1
        sh = "sh#{@fresh}"
        sym = base.end_with?("shl") ? "<<<" : ">>>"
        of = signed ? "#{lean}.ofInt #{sh}" : "#{lean}.ofNat #{sh}"
        emit([:let, dst, ["let #{sh} ← Cxx.shiftBy #{bits} #{amount}"], "#{a} #{sym} (#{of})", uses])
      else
        CppLean.refuse("the operation #{op}")
      end
    end

    # C++20: a conversion between integers is the value modulo the width of the target.
    def convert(to, from_operand)
      e, from, uses = from_operand
      return [e, uses] if from == to
      return ["(#{e} != (0 : #{lean_type(from)}))", uses] if to == "bool"

      lean_to = lean_type(to)
      return ["(if #{e} then (1 : #{lean_to}) else 0)", uses] if from == "bool"

      _, from_bits, from_signed = INTS[from]
      _, to_bits, to_signed = INTS[to]
      e = paren(e)
      e = "#{e}.to#{from_signed ? '' : 'U'}Int#{to_bits}" if from_bits != to_bits
      e = "#{e}.to#{lean_to}" if from_signed != to_signed
      [e, uses]
    end

    def call(dst, expr)
      sym = expr[2]
      CppLean.refuse("an indirect call") unless sym.is_a?(Sym) && sym.sigil == "&"
      callee = @done[sym.name] or CppLean.refuse("a call of #{PathbProof::IRParse.demangle(sym.name)}")
      vals = []
      backs = []
      uses = []
      expr[3..].each_with_index do |arg, k|
        if callee.params[k][1] # a reference parameter
          v = target(arg)
          CppLean.refuse("a call that passes #{v} twice by reference") if vals.include?([:ref, v])
          vals << [:ref, v]
          uses << v
          backs << v if callee.refs.include?(k)
        else
          e, _, u = operand(arg)
          vals << [:val, paren(e)]
          uses.concat(u)
        end
      end
      args = vals.map { |_, v| v }
      CppLean.refuse("the result of a void call is used") if dst && callee.ret == "void"
      emit([:call, dst, callee.lean, args, backs, uses, callee.ret == "void"])
    end

    def branch(s, brk, cont)
      cond, ct, = operand(s[1])
      CppLean.refuse("a condition of type #{ct}") unless ct == "bool"
      arms = s[2..].to_h { |a| [a[0].to_s, a[1..]] }
      yes = new_block
      no = new_block
      join = new_block
      terminate([:if, cond, yes, no])
      { yes => arms["then"] || [], no => arms["else"] || [] }.each do |id, body|
        continue_at(id)
        stmts(body, brk, cont)
        terminate([:goto, join])
      end
      continue_at(join)
    end

    def loop_stmt(s, _cont)
      parts = s[1..].to_h { |a| [a[0].to_s, a[1..]] }
      body = new_block
      step = new_block
      exit = new_block
      terminate([:goto, body])
      continue_at(body)
      stmts(parts["body"] || [], exit, step)
      terminate([:goto, step])
      continue_at(step)
      stmts(parts["step"] || [], exit, step)
      terminate([:goto, body])
      continue_at(exit)
    end

    # The body of a switch runs from the `case` that matches to the next jump out; `case` and `default` are marks in it.
    def switch(s, cont)
      val, vt, vu = operand(s[1])
      body = s[2][1..]
      body = body[0][1..] while body.size == 1 && head(body[0]) == "block"
      exit = new_block
      marks = body.each_index.filter_map { |i| [i, new_block] if %w[case default].include?(head(body[i])) }.to_h
      marks.each do |i, id|
        next unless head(body[i]) == "case"

        CppLean.refuse("a case range") if body[i].size > 2
        c, = operand(body[i][1])
        nxt = new_block
        @fresh += 1
        flag = "sw#{@fresh}"
        @type[flag] = "bool"
        emit([:let, flag, [], "(#{val} == #{c})", vu])
        terminate([:if, flag, id, nxt])
        continue_at(nxt)
      end
      CppLean.refuse("a switch on #{vt}") unless INTS[vt]
      dflt = marks.find { |i, _| head(body[i]) == "default" }
      terminate([:goto, dflt ? dflt[1] : exit])
      continue_at(new_block)
      body.each_with_index do |st, i|
        if marks[i]
          terminate([:goto, marks[i]])
          continue_at(marks[i])
        else
          stmt(st, exit, cont)
        end
      end
      terminate([:goto, exit])
      continue_at(exit)
    end

    # --- analysis ----------------------------------------------------------------------------------------------

    def successors(term)
      case term[0]
      when :goto then [term[1]]
      when :if then [term[2], term[3]]
      else []
      end
    end

    def writes(st)
      case st[0]
      when :let then [st[1]]
      when :call then [st[1], *st[4]].compact
      else []
      end
    end

    def reads(st)
      case st[0]
      when :let then st[4]
      when :call then st[5]
      else []
      end
    end

    def mut_refs
      @params.each_with_index.filter_map { |(_, slot, _, is_ref), k| k if is_ref && @written.include?(var(slot)) }
    end

    def analyse
      @reach = []
      @succ = {}
      work = [0]
      until work.empty?
        id = work.pop
        next if @succ.key?(id)

        @succ[id] = successors(@blocks[id].term)
        @reach << id
        work.concat(@succ[id])
      end
      @written = @reach.flat_map { |id| @blocks[id].stmts.flat_map { |st| writes(st) } }.to_set
      @refs = mut_refs
      check_initialized
      use = {}
      defs = {}
      @reach.each do |id|
        u = Set.new
        d = Set.new
        @blocks[id].stmts.each do |st|
          reads(st).each { |v| u << v unless d.include?(v) }
          d.merge(writes(st))
        end
        term_reads(@blocks[id].term).each { |v| u << v unless d.include?(v) }
        use[id] = u
        defs[id] = d
      end
      @live = LeanCfg.liveness(@reach, @succ, use, defs)
      @heads = LeanCfg.loop_heads(@succ)
      @joins = LeanCfg.joins(@reach, @succ, @heads)
    end

    def ref_vars
      @refs.map { |k| var(@params[k][1]) }
    end

    def term_reads(term)
      case term[0]
      when :if then [term[1]]
      when :return then [term[1], *ref_vars].compact
      else []
      end
    end

    # Reading a variable before it has a value is undefined, and Lean has no such value: on every path to each read
    # there must be a write since the declaration.
    def check_initialized
      entry = { 0 => @params.map { |_, slot, _, _| var(slot) }.to_set }
      work = [0]
      until work.empty?
        id = work.pop
        have = entry[id].dup
        @blocks[id].stmts.each do |st|
          next have.delete(st[1]) if st[0] == :decl

          check_reads(reads(st), have)
          have.merge(writes(st))
        end
        check_reads(term_reads(@blocks[id].term), have)
        @succ[id].each do |s|
          now = entry[s] ? entry[s] & have : have.dup
          next if now == entry[s]

          entry[s] = now
          work << s
        end
      end
    end

    def check_reads(names, have)
      missing = names.find { |v| !have.include?(v) }
      CppLean.refuse("#{missing} may be read before it has a value") if missing
    end

    # --- emission ----------------------------------------------------------------------------------------------

    def block_params(id)
      id == 0 ? [] : @live[id].to_a.sort
    end

    def block_name(id)
      "#{@lean}.#{@heads.include?(id) ? 'loop' : 'join'}#{id}"
    end

    def result_type
      parts = [lean_type(ret_name)] + @refs.map { |k| lean_type(@params[k][2]) }
      "Cxx.Result #{parts.size == 1 ? parts[0] : "(#{parts.join(' × ')})"}"
    end

    def goto(id)
      return emit_block(id) unless @joins.include?(id)

      [([block_name(id)] + block_params(id)).join(" ")]
    end

    def emit_block(id)
      b = @blocks[id]
      b.stmts.flat_map { |st| emit_stmt(st) } + emit_term(b.term)
    end

    def emit_stmt(st)
      case st[0]
      when :decl then []
      when :let
        _, dst, pre, expr, = st
        return ["let #{dst} #{pre[0]}"] if expr.nil?

        pre + ["let #{dst} := #{expr}"]
      when :call
        _, dst, callee, args, backs, _, void = st
        names = backs.map { @fresh += 1; "back#{@fresh}" }
        res = void ? "_" : (dst || "_")
        parts = [res] + names
        pat = names.empty? ? res : "(#{parts.join(', ')})"
        ["let #{pat} ← #{([callee] + args).join(' ')}"] + backs.zip(names).map { |v, n| "let #{v} := #{n}" }
      end
    end

    def emit_term(term)
      case term[0]
      when :goto then goto(term[1])
      when :if
        ["if #{term[1]} then do"] + goto(term[2]).map { |l| "  #{l}" } + ["else do"] + goto(term[3]).map { |l| "  #{l}" }
      when :return
        vals = [term[1] || "()"] + ref_vars
        ["pure #{vals.size == 1 ? vals[0] : "(#{vals.join(', ')})"}"]
      when :fail then ["Rust.fail .#{term[1]}"]
      end
    end

    # [the Lean text, what a caller needs to know]
    def translate
      CppLean.refuse("a result that is a pointer or a reference") if pointer?(@fn[:ret_type])
      lean_type(ret_name)
      # A function may call itself: what it returns of its reference parameters is known once it is lowered, so
      # assume each is written.
      @params = parameters
      own_refs = @params.each_index.select { |k| @params[k][3] }
      @done = @done.merge(@fn[:name] => Done.new(@lean, own_refs, @params.map { |_, _, t, r| [t, r] }, ret_name))
      @alias = {}
      lower
      analyse
      recursive = @blocks.any? { |b| b.stmts.any? { |st| st[0] == :call && st[2] == @lean } }
      CppLean.refuse("a recursive function that does not write a reference parameter it has") if recursive && @refs != own_refs
      names = {}
      units = {}
      @joins.each do |id|
        params = block_params(id).map { |v| " (#{v} : #{lean_type(@type[v])})" }
        units[id] = ["#{block_name(id)}#{params.join} : #{result_type}", emit_block(id)]
        names[id] = block_name(id)
      end
      signature = @params.map { |_, slot, ty, _| " (#{var(slot)} : #{lean_type(ty)})" }.join
      units[0] = ["#{@lean}#{signature} : #{result_type}", emit_block(0)]
      names[0] = @lean
      info = Done.new(@lean, @refs, @params.map { |_, _, t, r| [t, r] }, ret_name)
      [LeanCfg.order(units, names, PathbProof::IRParse.demangle(@fn[:name])), info]
    end
  end

  # The name of a function in Lean: its unqualified C++ name, numbered when two have the same.
  def self.function_name(sym, taken)
    base = PathbProof::IRParse.demangle(sym).sub(/\(.*\z/, "").split("::").last
    name = base
    k = 1
    name = "#{base}_#{k += 1}" while taken.include?(name)
    taken << name
    lean_name(name)
  end

  # The Lean module for the IR of a translation unit.
  def self.translate(ir, namespace)
    mod = PathbProof::IRParse.parse_module(ir)
    taken = Set.new
    pending = mod[:functions].values.map { |f| [f, function_name(f[:name], taken)] }
    done = {}
    why = {}
    bodies = []
    loop do
      progress = false
      pending.dup.each do |fn, lean|
        begin
          text, info = Translator.new(fn, lean, done, mod[:layout]).translate
        rescue Refused => e
          why[lean] = e.message
          next
        end
        done[fn[:name]] = info
        bodies << text
        pending.delete([fn, lean])
        progress = true
      end
      break unless progress
    end
    skipped = pending.map { |_, lean| "-- not translated: #{lean} (#{why[lean]})" }
    out = +"import RustModel\n\n-- Written by scripts/cpp-to-lean.rb from Path B's IR of a C++ program. Do not edit.\n"
    out << "-- A result is a value, undefined behaviour, or divergence (`Cxx.Result`, lean/RustModel).\n"
    out << "-- A reference parameter is a value, and one the function writes is returned after the result. References\n"
    out << "-- are taken to name distinct objects: a theorem says nothing about a call that passes one object twice.\n\n"
    out << "namespace #{namespace}\n\n" << bodies.join
    out << skipped.join("\n") << "\n\n" unless skipped.empty?
    out << "end #{namespace}\n"
    [out, done.values.map(&:lean), skipped]
  end
end

if $PROGRAM_NAME == __FILE__
  root = File.expand_path(File.join(File.dirname($0), ".."))
  out_path = nil
  namespace = nil
  std = "c++20"
  src = nil
  args = ARGV.dup
  until args.empty?
    a = args.shift
    case a
    when "-o" then out_path = args.shift
    when "--namespace" then namespace = args.shift
    when "--std" then std = args.shift
    else src = a
    end
  end
  unless src
    warn "usage: scripts/cpp-to-lean.rb prog.cpp [-o out.lean] [--namespace NAME] [--std STD]"
    exit 4
  end
  namespace ||= File.basename(src, ".*").split(/[^A-Za-z0-9]+/).reject(&:empty?).map(&:capitalize).join
  # Signed overflow is undefined, so ask for the checked operations instead of the wrapping ones nfcxx compiles with.
  ir, err, status = Open3.capture3({ "NFCXX_IR_OVERFLOW" => "trap", "NFCXX_IR_NSW" => nil }, "ruby", File.join(root, "scripts/pathb-dump.rb"), "--ir", "--proof", "-std=#{std}", src)
  unless status.success?
    warn err
    exit 1
  end
  lean, done, skipped = CppLean.translate(ir, namespace)
  out_path ? File.write(out_path, lean) : print(lean)
  warn "cpp-to-lean: #{done.size} functions written, #{skipped.size} left out"
end
