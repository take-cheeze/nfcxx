# frozen_string_literal: true

# The lowering of BEAM functions to C against erts's own term macros (docs/notes/beam-pathb.md, "Lowering"). The C is compiled
# with the compiler that builds erts (nfcc for the whole path, or the host's), linked into erts, and attached to a loaded
# module at run time (tools/beambc/runtime/beambc_rt.c). A function the lowering does not take whole stays interpreted.
#
# One C function per BEAM function, `static Eterm f<N>(Process *c_p, Eterm *reg, int entry)`: entry 0 is the function's start,
# entry K the Kth resume point, the instruction after the Kth non-tail call. x registers stay in `reg`, y registers on the
# process stack (E[1 + n], E[0] is the continuation-pointer word), so the state at a call is the one the emulator already
# keeps. Every call is a trap to the emulator (c_p->i, freason TRAP) with the return address a stub that calls back in.
require_relative "beam_file"

module Beambc
  class Unsupported < StandardError; end

  class LowerC
    SMALL_MAX = (1 << 59) - 1
    SMALL_MIN = -(1 << 59)

    # erlang:Name/Arity imports that the lowering knows how to do inline
    ARITH = { "+" => ["add", "erts_mixed_plus", "+"], "-" => ["sub", "erts_mixed_minus", "-"], "*" => ["mul", "erts_mixed_times", "*"] }.freeze

    attr_reader :skipped

    def initialize(bf, prefix)
      @bf = bf
      @p = prefix
      @skipped = []
      @fn_by_entry = {}
      bf.functions.each_with_index { |f, i| @fn_by_entry[f[:entry]] = [i, f] }
    end

    def cstr(s)
      "\"" + s.b.each_byte.map { |b| (b >= 32 && b < 127 && b != 34 && b != 92 && b != 63) ? b.chr : format("\\%03o", b) }.join + "\""
    end

    def generate
      out = []
      funcs = []
      @locals = [] # [name_atom_index, arity] referenced by calls, in order of first use
      bf = @bf
      # pass 1: which functions can be lowered at all (a call to one of them may be a direct C call); pass 2: the code
      @lowered = {}
      @catches = []
      bf.functions.each_with_index do |f, idx|
        lower_function(f, idx)
        @lowered[idx] = true
      rescue Unsupported
        nil
      end
      @locals = []
      @catches = []
      @big = {}
      @bigbytes = {}
      bf.functions.each_with_index do |f, idx|
        begin
          code, nres = lower_function(f, idx)
          out << code
          funcs << [idx, f, nres]
        rescue Unsupported => e
          # the catch handlers it registered before it failed are not in the table: the indices of the later ones follow
          @catches.reject! { |ci, _| ci == idx }
          @skipped << [bf.atom_name(f[:name]), f[:arity], e.message]
        end
      end
      head = []
      head << "/* module #{bf.module_name}: #{funcs.size} functions lowered, #{@skipped.size} left to the interpreter */"
      head << "static const char *const #{@p}atom_names[] = {#{bf.atoms.map { |a| cstr(a) }.join(', ')}};"
      head << "static Eterm #{@p}atoms[#{bf.atoms.size + 1}];"
      imps = bf.imports.map { |m, f, a| "{#{cstr(bf.atom_name(m))}, #{cstr(bf.atom_name(f))}, #{a}}" }
      head << "static const BcImport #{@p}imports[] = {#{imps.empty? ? '{0, 0, 0}' : imps.join(', ')}};"
      head << "static Export *#{@p}imp[#{[bf.imports.size, 1].max}];"
      head << "static ErtsBifFunc #{@p}bif[#{[bf.imports.size, 1].max}];"
      locs = @locals.map { |n, a| "{#{cstr(bf.atom_name(n))}, #{a}}" }
      head << "static const BcLocal #{@p}locals[] = {#{locs.empty? ? '{0, 0}' : locs.join(', ')}};"
      head << "static ErtsCodePtr #{@p}loc[#{[@locals.size, 1].max}];"
      all_lits = bf.literals.map { |b| b.bytes }
      (@bigbytes || {}).sort.each { |i, bytes| all_lits[i] = bytes }
      lits = all_lits.each_with_index.map { |bytes, i| "static const unsigned char #{@p}lit#{i}[] = {#{bytes.join(',')}};" }
      head.concat(lits)
      head << "static const BcLit #{@p}lits[] = {#{all_lits.empty? ? '{0, 0}' : all_lits.each_with_index.map { |b, i| "{#{@p}lit#{i}, #{b.size}}" }.join(', ')}};"
      head << "static Eterm #{@p}lit[#{[all_lits.size, 1].max}];"
      funs = bf.funs.map { |f| "{#{f[5]}, #{f[3]}, #{f[1] - f[4]}}" } # old uniq, index, arity less the free variables
      head << "static const BcFun #{@p}funs[] = {#{funs.empty? ? '{0, 0, 0}' : funs.join(', ')}};"
      head << "static const ErlFunEntry *#{@p}fe[#{[bf.funs.size, 1].max}];"
      head << "static Eterm #{@p}catch[#{[@catches.size, 1].max}];"
      head << "static unsigned char #{@p}att[#{[bf.functions.size, 1].max}];"
      head << "static const ErtsCodeMFA *#{@p}mfa[#{[bf.functions.size, 1].max}];"
      # forward declarations of the entries and resume functions
      decl = funcs.flat_map do |idx, _f, nres|
        ["static Eterm #{@p}f#{idx}(Process *, Eterm *, int, int);", "static Eterm #{@p}e#{idx}(Process *, Eterm *, ErtsCodePtr);"] + (1..nres).map { |k| "static Eterm #{@p}e#{idx}_r#{k}(Process *, Eterm *, ErtsCodePtr);" }
      end
      funcs.each { |idx, _f, nres| decl << "static BeamInstr *#{@p}sa#{idx}[#{nres + 1}];" }
      tail = []
      funcs.each do |idx, f, nres|
        # stub 0 is the error stub, only for a function with a frame (without one E[0] is already the caller's continuation pointer)
        has_frame = f[:code].any? { |_, n, _| n.start_with?("allocate") }
        tail << "static const BcFn #{@p}sf#{idx}[] = {#{([has_frame ? "#{@p}e#{idx}" : "0"] + (1..nres).map { |k| "#{@p}e#{idx}_r#{k}" }).join(', ')}};"
      end
      tail << "static BcFunc #{@p}funcs[] = {"
      funcs.each do |idx, f, nres|
        tail << "    {#{cstr(bf.atom_name(f[:name]))}, #{f[:arity]}, #{@p}e#{idx}, #{nres + 1}, #{@p}sf#{idx}, #{@p}sa#{idx}, &#{@p}att[#{idx}], &#{@p}mfa[#{idx}], 0},"
      end
      tail << "    {0, 0, 0, 0, 0, 0, 0, 0, 0}};"
      pos = {}
      funcs.each_with_index { |(idx, _f, _n), i| pos[idx] = i }
      cs = @catches.select { |ci, _| pos[ci] }.map { |ci, k| "{#{pos[ci]}, #{k}}" }
      tail << "static const BcCatch #{@p}catches[] = {#{cs.empty? ? '{0, 0}' : cs.join(', ')}};"
      tail << "BcModule #{@p}module = {#{cstr(bf.module_name)}, #{bf.atoms.size}, #{@p}atom_names, #{@p}atoms, #{bf.imports.size}, #{@p}imports, #{@p}imp, #{@p}bif, #{bf.funs.size}, #{@p}funs, #{@p}fe, #{cs.size}, #{@p}catches, #{@p}catch, #{all_lits.size}, #{@p}lits, #{@p}lit, #{@locals.size}, #{@p}locals, #{@p}loc, #{funcs.size}, #{@p}funcs, 0};"
      (head + decl + out + tail).join("\n") + "\n"
    end

    private

    def local_index(name, arity)
      i = @locals.index([name, arity])
      return i if i

      @locals << [name, arity]
      @locals.size - 1
    end

    # ---- operands ------------------------------------------------------------------------------------------------

    def val(o)
      case o[0]
      when :x, :xt then "reg[#{o[1]}]"
      when :y, :yt then "E[#{o[1] + 1}]"
      when :a then o[1].zero? ? "NIL" : "#{@p}atoms[#{o[1]}]"
      when :lit then "#{@p}lit[#{o[1]}]"
      when :i
        return "#{@p}lit[#{big_literal(o[1])}]" unless o[1].between?(SMALL_MIN, SMALL_MAX)

        "make_small(#{o[1]}L)"
      else raise Unsupported, "operand #{o[0]}"
      end
    end

    # bs_match: the commands run in order on the match context; the first that does not hold jumps to the fail label.
    def bs_match(fail, ctx, cmds)
      ctx_s = val(ctx)
      # the heap the extracted fields need, reserved once up front as the loader's generator does
      words = []
      live = nil
      j = 0
      arity = { "ensure_at_least" => 2, "ensure_exactly" => 1, "skip" => 1, "get_tail" => 3, "binary" => 5, "integer" => 5, "=:=" => 3 }
      while j < cmds.size
        nm = @bf.atom_name(cmds[j][1])
        n = arity[nm] or raise Unsupported, "bs_match command #{nm}"
        a = cmds[j + 1, n]
        case nm
        when "get_tail" then words << "BUILD_SUB_BITSTRING_HEAP_NEED"; live ||= a[0]
        when "binary" then words << "erts_extracted_bitstring_size(#{num_val(a[2])} * #{num_val(a[3])})"; live ||= a[0]
        when "integer"
          if num_val(a[2]).to_i * num_val(a[3]).to_i >= 60
            words << "BIG_NEED_FOR_BITS(#{num_val(a[2])} * #{num_val(a[3])})"
            live ||= a[0]
          end
        end
        j += n + 1
      end
      l = ["{ Eterm ctx = #{ctx_s}; ErlSubBits *sb;"]
      unless words.empty?
        raise Unsupported, "bs_match live operand" unless live && live[0] == :u

        l << "  E = bc_gc_preserve(c_p, reg, E, #{words.join(' + ')}, #{live[1]}, &ctx);"
      end
      l << "  sb = BC_SB(ctx);"
      i = 0
      while i < cmds.size
        c = cmds[i]
        raise Unsupported, "bs_match command operand" unless c[0] == :a

        name = @bf.atom_name(c[1])
        take = lambda do |n|
          args = cmds[i + 1, n]
          i += n + 1
          args
        end
        case name
        when "ensure_at_least"
          stride, unit = take.call(2).map { |o| num(o) }
          l << "  if (sb->end - sb->start < #{stride}#{unit > 1 ? " || ((sb->end - sb->start) - #{stride}) % #{unit} != 0" : ""}) #{fail_to(fail)}"
        when "ensure_exactly"
          stride, = take.call(1).map { |o| num(o) }
          l << "  if (sb->end - sb->start != #{stride}) #{fail_to(fail)}"
        when "skip"
          stride, = take.call(1).map { |o| num(o) }
          l << "  sb->start += #{stride};"
        when "get_tail"
          _live, _unit, dest = take.call(3)
          l << "  { Eterm b = bc_sub_bits(c_p, sb, sb->start, sb->end - sb->start); #{dst(dest)} = b; }"
        when "binary"
          _live, _flags, size, unit, dest = take.call(5)
          bits = "#{num_val(size)} * #{num_val(unit)}"
          l << "  { Eterm b = bc_sub_bits(c_p, sb, sb->start, #{bits}); sb->start += #{bits}; #{dst(dest)} = b; }"
        when "integer"
          _live, flags, size, unit, dest = take.call(5)
          l << "  { Eterm r; c_p->stop = E; r = erts_bs_get_integer_2(c_p, #{num_val(size)} * #{num_val(unit)}, #{flags_expr(flags)}, sb); #{dst(dest)} = r; }"
        when "=:="
          _live, size, value = take.call(3)
          l << "  { if (bc_peek_bits(sb, #{num_val(size)}) != #{num_val(value)}UL) #{fail_to(fail)} sb->start += #{num_val(size)}; }"
        else
          raise Unsupported, "bs_match command #{name}"
        end
      end
      l << "}"
      l
    end

    # bs_create_bin Fail Alloc Live Unit Dst {list, Segments}: the segments are described by a static table after the loader's
    # create_bin generator (the type that a fixed size makes, the flags), and bc_create_bin does the emulator's work.
    BSC = { "append" => 0, "private_append" => 1, "binary" => 2, "binary_fixed" => 3, "binary_all" => 4, "float" => 5, "float_fixed" => 6,
            "integer" => 7, "integer_fixed" => 8, "string" => 9, "utf8" => 10, "utf16" => 11, "utf32" => 12 }.freeze

    def bs_opnd(o)
      case o[0]
      when :x, :xt then "BC_OPND(BC_O_X, #{o[1]})"
      when :y, :yt then "BC_OPND(BC_O_Y, #{o[1] + 1})"
      when :lit then "BC_OPND(BC_O_LIT, #{o[1]})"
      when :a then "BC_OPND(BC_O_ATOM, #{o[1]})"
      when :i
        o[1].between?(-(1 << 40), 1 << 40) && o[1].between?(SMALL_MIN, SMALL_MAX) ? "BC_OPND(BC_O_IMM, #{o[1]}L)" : "BC_OPND(BC_O_LIT, #{big_literal(o[1])})"
      else raise Unsupported, "bs_create_bin operand #{o[0]}"
      end
    end

    def bs_create_bin(ops)
      raise Unsupported, "bs_create_bin with a fail label" unless ops[0][0] == :f && ops[0][1].zero?

      segs = ops[5][1].each_slice(6).to_a
      raise Unsupported, "bs_create_bin segments" if segs.empty? || segs.any? { |g| g.size != 6 }

      rows = []
      strs = []
      segs.each_with_index do |(nm, sn, un, fl, src, size), k|
        name = @bf.atom_name(nm[1])
        unit = num(un)
        fixed = 0
        str = "0"
        sizecode = "0"
        fixed_ok = ->(sz) { sz[0] == :i && sz[1] >= 0 && sz[1] * unit < (1 << 56) }
        type =
          case name
          when "append" then 0
          when "private_append" then 1
          when "binary"
            if size[0] == :a && @bf.atom_name(size[1]) == "all" then 4
            elsif fixed_ok.call(size) then fixed = size[1] * unit; unit = 0; 3
            else 2
            end
          when "float", "integer"
            if fixed_ok.call(size) then fixed = size[1] * unit; unit = 0; name == "float" ? 6 : 8
            else name == "float" ? 5 : 7
            end
          when "string"
            raise Unsupported, "bs_create_bin string operand" unless src[0] == :u && size[0] == :i

            fixed = size[1]
            unit = 0
            strs << [k, @bf.strings.byteslice(src[1], size[1]).bytes]
            str = "bcstr#{k}"
            9
          when "utf8" then 10
          when "utf16" then 11
          when "utf32" then fixed = 32; 12
          else raise Unsupported, "bs_create_bin segment #{name}"
          end
        srccode = type == 9 ? "0" : bs_opnd(src)
        sizecode = bs_opnd(size) if [2, 5, 7].include?(type)
        flit = fl[0] == :lit ? fl[1] : -1
        rows << "{ {#{type}, #{unit}, #{num(sn) << 3}, 0, 0}, #{srccode}, #{sizecode}, #{flit}, #{fixed}, #{str} }"
      end
      l = ["{"]
      strs.each { |k, bytes| l << "  static const byte bcstr#{k}[] = {#{bytes.empty? ? '0' : bytes.join(', ')}};" }
      l << "  static const BcSeg bcs[] = {"
      rows.each { |r| l << "    #{r}," }
      l << "  };"
      l << "  Eterm out;"
      l << "  if (!bc_create_bin(c_p, reg, &E, #{heap_words(ops[1])}, #{num(ops[2])}, #{segs.size}, bcs, #{@p}lit, #{@p}atoms, &out)) BC_FAIL(#{errstub});"
      l << "  #{dst(ops[4])} = out;"
      l << "}"
      l
    end

    # select_val: a few values are compared in turn; many small integers are a switch; many atoms are looked up in a table sorted by
    # the atom's term, built the first time the instruction runs (atoms are numbered by the VM, so the order is known only then) -- until
    # then, or while another scheduler is building it, the comparisons are made in turn
    def select_val(ops)
      pairs = ops[2][1].each_slice(2).to_a
      chain = lambda do
        pairs.map { |v, f| v[0] == :lit ? "if (EQ(v, #{val(v)})) #{fail_to(f)}" : "if (v == #{val(v)}) #{fail_to(f)}" } + [fail_to(ops[1])]
      end
      l = ["{ Eterm v = #{val(ops[0])};"]
      kinds = pairs.map { |v, _| v[0] }.uniq
      if pairs.size >= 6 && kinds == [:i] && pairs.all? { |v, _| v[1].between?(SMALL_MIN, SMALL_MAX) }
        l << "  switch (v) {"
        pairs.each { |v, f| l << "  case #{val(v)}: #{fail_to(f)}" }
        l << "  default: #{fail_to(ops[1])} }"
      elsif pairs.size >= 8 && kinds == [:a]
        n = pairs.size
        l << "  static BcSel sel[#{n}]; static int st;"
        l << "  if (__atomic_load_n(&st, __ATOMIC_ACQUIRE) != 2) {"
        l << "    int e = 0;"
        l << "    if (__atomic_compare_exchange_n(&st, &e, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {"
        l << "      Eterm ks[#{n}] = {#{pairs.map { |v, _| val(v) }.join(', ')}};"
        l << "      bc_sel_build(sel, ks, #{n}); __atomic_store_n(&st, 2, __ATOMIC_RELEASE); } }"
        l << "  if (__atomic_load_n(&st, __ATOMIC_ACQUIRE) == 2) {"
        l << "    switch (bc_sel_find(sel, #{n}, v)) {"
        pairs.each_with_index { |(_v, f), i| l << "    case #{i}: #{fail_to(f)}" }
        l << "    default: #{fail_to(ops[1])} } }"
        chain.call.each { |c| l << "  #{c}" }
      else
        chain.call.each { |c| l << "  #{c}" }
      end
      l << "}"
      l
    end

    # a lookup in a map of a key: a literal key is hashed once (a hash map would hash it on every lookup)
    def map_get(k, i) = map_get_expr(k, "map", val(k), i)

    def map_get_expr(k, map, key, i)
      return "get_map_element(#{map}, #{key})" unless %i[a lit i].include?(k[0])

      "({ static erts_ihash_t hx#{i}; static int hr#{i}; if (!hr#{i}) { hx#{i} = erts_map_hash(#{key}); hr#{i} = 1; } get_map_element_hash(#{map}, #{key}, hx#{i}); })"
    end

    # the flags operand of a matched field: nil, a literal list or a number
    def flags_expr(o)
      case o[0]
      when :a then "0"
      when :lit then "bc_match_flags(#{@p}lit[#{o[1]}])"
      when :u then o[1].to_s
      else raise Unsupported, "flags operand #{o[0]}"
      end
    end

    def num_val(o)
      raise Unsupported, "bs_match operand #{o[0]}" unless %i[u i].include?(o[0])
      raise Unsupported, "bs_match operand is negative" if o[1].negative?

      o[1].to_s
    end

    # An integer that is not a small is a literal of the module, in external term format after the ones of the file.
    def big_literal(v)
      @big ||= {}
      @bigbytes ||= {}
      return @big[v] if @big[v]

      idx = @bf.literals.size + @big.size
      @big[v] = idx
      @bigbytes[idx] = bytes_of(v)
      idx
    end

    def bytes_of(v)
      digits = []
      a = v.abs
      (digits << (a & 0xff); a >>= 8) while a > 0
      (digits.size < 256 ? [131, 110, digits.size, v.negative? ? 1 : 0] : [131, 111] + [digits.size].pack("N").bytes + [v.negative? ? 1 : 0]) + digits
    end

    def dst(o)
      case o[0]
      when :x, :xt then "reg[#{o[1]}]"
      when :y, :yt then "E[#{o[1] + 1}]"
      else raise Unsupported, "destination #{o[0]}"
      end
    end

    # an operand as erts's map functions want it, reading registers after any garbage collection themselves: a register by its
    # loader tag, anything else by its value
    def ldr(o)
      case o[0]
      when :x, :xt then "make_loader_x_reg(#{o[1]})"
      when :y, :yt then "make_loader_y_reg(#{o[1] + 1})" # the loader counts the continuation-pointer word: y(N) is E[N]
      else val(o)
      end
    end

    def num(o)
      raise Unsupported, "operand #{o[0]} where a number is expected" unless o[0] == :u

      o[1]
    end

    def heap_words(o)
      case o[0]
      when :u then o[1].to_s
      when :alloc then (o[1].map { |k, n| "#{n} * #{['1', 'FLOAT_SIZE_OBJECT', 'ERL_FUN_SIZE'][k]}" }.join(" + ").then { |s| s.empty? ? "0" : s })
      else raise Unsupported, "heap size operand #{o[0]}"
      end
    end

    def lbl(o)
      raise Unsupported, "label operand #{o[0]}" unless o[0] == :f

      o[1]
    end

    # ---- one function --------------------------------------------------------------------------------------------

    def lower_function(f, idx)
      @idx = idx
      @nres = 0
      @fn = f
      @self = idx
      @entry_target = {}                  # resume point => the label the entry switch jumps to (a call's R<k>, or a catch handler's label)
      @catch_labels = {}                  # handler label => resume point, for this function
      @catches.reject! { |c| c[0] == idx } # lowered again (the second pass): start over
      body = []
      f[:code].each { |_op, name, ops| body.concat(instruction(name, ops)) }
      used_labels = {}
      body.each { |l| l.scan(/goto L(\d+);/) { |(n)| used_labels[n.to_i] = true } }
      @catch_labels.each_key { |lb| used_labels[lb] = true }
      header = []
      header << "static Eterm #{@p}f#{idx}(Process *c_p, Eterm *reg, int entry, int depth)"
      header << "{"
      header << "    Eterm *E = c_p->stop;"
      header << "    switch (entry) {"
      header << "    case 0: break;"
      (1..@nres).each { |k| header << "    case #{k}: goto #{@entry_target[k] || "R#{k}"};" }
      header << "    }"
      header << "START:;"
      @entry_target.each_value { |t| used_labels[t[1..].to_i] = true if t.start_with?("L") }
      lines = body.reject { |l| (m = l.match(/\AL(\d+):;\z/)) && !used_labels[m[1].to_i] }
      fi = f[:info_label]
      code = header + lines
      # the function_clause exit: the func_info label (no clause matched; the arguments are still in x0..x(arity-1))
      code << "L#{fi}:; c_p->freason = EXC_FUNCTION_CLAUSE; c_p->current = #{@p}mfa[#{idx}]; BC_MARK(E, #{errstub}); c_p->stop = E; return THE_NON_VALUE;" if used_labels[fi]
      code << "    c_p->freason = EXC_FUNCTION_CLAUSE; BC_MARK(E, #{errstub}); c_p->stop = E; return THE_NON_VALUE; /* fell off the end */"
      code << "}"
      code << "static Eterm #{@p}e#{idx}(Process *c_p, Eterm *reg, ErtsCodePtr I) { (void) I; return #{@p}f#{idx}(c_p, reg, 0, bc_tls_depth); }"
      (1..@nres).each { |k| code << "static Eterm #{@p}e#{idx}_r#{k}(Process *c_p, Eterm *reg, ErtsCodePtr I) { (void) I; return #{@p}f#{idx}(c_p, reg, #{k}, 0); }" }
      [code.join("\n"), @nres]
    end

    # A BIF called through its C function (the one the emulator's guard-BIF instructions call): the arguments in an array, the
    # result a term or THE_NON_VALUE with freason set. A failure jumps to the label, or, in a body, raises the BIF's own error with
    # its arguments. gc_bif and bif differ only in the register count the emulator gives the garbage collector; these BIFs do not
    # collect (they allocate in heap fragments), so the count is not needed.
    NO_GENERIC = [].freeze

    # erlang:length/1 of a long list yields (erts_trapping_length_1 returns with freason TRAP and its state in x(Live)..x(Live+2)):
    # the loop is a resume point whose stub is the address the emulator continues from after the context switch.
    def length_loop(ops, imp_idx)
      live = num(ops[1])
      k = resume_point
      @entry_target[k] = "LN#{k}"
      fail_code = ops[0][1].zero? ? "BC_BIF_ERROR_ARGS(BIF_TRAP_EXPORT(BIF_length_1), #{errstub}, 1, (&reg[#{live + 2}]));" : fail_to(ops[0])
      ["reg[#{live}] = #{val(ops[3])}; reg[#{live + 1}] = make_small(0); reg[#{live + 2}] = reg[#{live}];",
       "LN#{k}:;",
       "{ Eterm r; c_p->stop = E; r = erts_trapping_length_1(c_p, reg + #{live}); E = c_p->stop;",
       "  if (is_value(r)) { #{dst(ops[4])} = r; }",
       "  else if (c_p->freason == TRAP) { c_p->stop = E; c_p->i = (ErtsCodePtr) #{@p}sa#{@idx}[#{k}]; c_p->arity = #{live + 3}; c_p->freason = TRAP; return THE_NON_VALUE; }",
       "  else { #{fail_code} } }"]
    end

    def generic_bif(fail, imp_idx, args, dest)
      m, f, ar = @bf.imports.fetch(imp_idx)
      mod = @bf.atom_name(m)
      fun = @bf.atom_name(f)
      raise Unsupported, "bif #{mod}:#{fun}/#{ar} traps" if mod == "erlang" && NO_GENERIC.include?(fun)

      fail_code = fail.nil? || fail[1].zero? ? "BC_BIF_ERROR_ARGS(#{@p}imp[#{imp_idx}], #{errstub}, #{args.size}, args);" : fail_to(fail)
      l = ["{ Eterm args[3] = {0, 0, 0}; Eterm r = THE_NON_VALUE;"]
      args.each_with_index { |a, i| l << "  args[#{i}] = #{val(a)};" }
      # map_get/2 and is_map_key/2 on a map are the lookup itself; anything else (no map, no key) is the BIF's to report
      if mod == "erlang" && ar == 2 && %w[map_get is_map_key].include?(fun)
        get = "({ Eterm map = args[1], key = args[0]; is_map(map) ? #{map_get_expr(args[0], 'map', 'key', 0)} : THE_NON_VALUE; })"
        l << (fun == "map_get" ? "  r = #{get};" : "  { Eterm v = #{get}; if (is_value(v)) r = am_true; else if (is_map(args[1])) r = am_false; }")
        l << "  if (is_non_value(r)) {"
      else
        l << "  {"
      end
      l << "  c_p->stop = E; r = #{@p}bif[#{imp_idx}](c_p, args, (ErtsCodePtr) #{@p}bif); E = c_p->stop;"
      l << "  if (is_non_value(r)) { #{fail_code} } }"
      l << "  #{dst(dest)} = r; }"
      l
    end

    def errstub = "(Eterm) #{@p}sa#{@idx}[0]"

    def fail_to(o)
      "goto L#{lbl(o)};"
    end

    def trap(addr, arity)
      "{ c_p->stop = E; c_p->i = (ErtsCodePtr) (#{addr}); c_p->arity = #{arity}; c_p->freason = TRAP; return THE_NON_VALUE; }"
    end

    # A call to a function of this module that is lowered is a C call while the C stack is shallow and reductions last; the
    # return address is stored first, as for the trap, so that an exception, a GC or a trap in the callee sees the same stack
    # the emulator would. A callee that returns a value is completed here as the emulator's return would (the slot is NIL again).
    def direct_target(l)
      entry = @fn_by_entry[lbl(l)] or return nil
      i, = entry
      @lowered[i] ? i : nil
    end

    def direct_call(l, arity, k)
      gi = direct_target(l) or return ["E[0] = (Eterm) #{@p}sa#{@idx}[#{k}];"]
      ["E[0] = (Eterm) #{@p}sa#{@idx}[#{k}];",
       "if (depth < BC_MAX_DEPTH && c_p->fcalls > 0 && #{@p}att[#{gi}]) {",
       "  Eterm r; c_p->fcalls--; c_p->stop = E; r = #{@p}f#{gi}(c_p, reg, 0, depth + 1);",
       "  if (is_non_value(r)) return r;",
       "  reg[0] = r; E = c_p->stop; E[0] = NIL; goto R#{k}; }"]
    end

    # A call through an export (or a fun's code address): a C call when the target is a native entry, else the trap.
    def native_call(addr, arity, k)
      ["{ ErtsCodePtr a = #{addr};",
       "  if (bc_native(a) && depth < BC_MAX_DEPTH && c_p->fcalls > 0) {",
       "    Eterm r; c_p->fcalls--; c_p->stop = E; r = bc_native_call(c_p, reg, a, depth + 1);",
       "    if (is_non_value(r)) return r;",
       "    reg[0] = r; E = c_p->stop; E[0] = NIL; goto R#{k}; }",
       "  #{trap('a', arity)} }",
       "R#{k}:;"]
    end

    def native_tail(addr, arity)
      ["{ ErtsCodePtr a = #{addr};",
       "  if (bc_native(a) && depth < BC_MAX_DEPTH && c_p->fcalls > 0) {",
       "    c_p->fcalls--; c_p->stop = E; return bc_native_call(c_p, reg, a, depth + 1); }",
       "  #{trap('a', arity)} }"]
    end

    def direct_tail(l, arity)
      gi = direct_target(l) or return []
      if gi == @self
        ["if (c_p->fcalls > 0) { c_p->fcalls--; goto START; }"]
      else
        ["if (depth < BC_MAX_DEPTH && c_p->fcalls > 0 && #{@p}att[#{gi}]) { c_p->fcalls--; c_p->stop = E; return #{@p}f#{gi}(c_p, reg, 0, depth + 1); }"]
      end
    end

    # The handler label of a try or catch is entered by the emulator through a stub, like the instruction after a call: a resume point
    # whose entry-switch case jumps to the label, and a catch tag (a row of the module's catch table, made at attach) naming it.
    def catch_tag(lbl_op)
      lb = lbl(lbl_op)
      k = @catch_labels[lb]
      unless k
        k = resume_point
        @catch_labels[lb] = k
        @entry_target[k] = "L#{lb}"
        @catches << [@idx, k]
      end
      "#{@p}catch[#{@catches.index([@idx, k])}]"
    end

    def resume_point
      @nres += 1
      @nres
    end

    def local_target(l)
      entry = @fn_by_entry[lbl(l)] or raise Unsupported, "call to label #{lbl(l)}, not a function entry"
      _i, tf = entry
      "#{@p}loc[#{local_index(tf[:name], tf[:arity])}]"
    end

    def ext_target(o)
      "bc_dispatch_addr(#{@p}imp[#{num(o)}])"
    end

    def small2(a, b) = "is_small(#{a}) && is_small(#{b})"

    def instruction(name, ops)
      case name
      when "label" then ["L#{ops[0][1]}:;"]
      when "line", "nif_start", "executable_line", "debug_line", "int_code_end" then []
      when "move" then ["#{dst(ops[1])} = #{val(ops[0])};"]
      when "swap" then ["{ Eterm t = #{val(ops[0])}; #{dst(ops[0])} = #{val(ops[1])}; #{dst(ops[1])} = t; }"]
      when "jump" then [fail_to(ops[0])]
      when "return" then ["c_p->stop = E; return reg[0];"]

      # calls: every call is a trap to the emulator; a non-tail call returns to a stub that calls the resume point
      when "call"
        k = resume_point
        direct_call(ops[1], num(ops[0]), k) + [trap(local_target(ops[1]), num(ops[0])), "R#{k}:;"]
      when "call_ext"
        k = resume_point
        ["E[0] = (Eterm) #{@p}sa#{@idx}[#{k}];"] + native_call(ext_target(ops[1]), num(ops[0]), k)
      when "call_only" then direct_tail(ops[1], num(ops[0])) + [trap(local_target(ops[1]), num(ops[0]))]
      when "call_ext_only" then native_tail(ext_target(ops[1]), num(ops[0]))
      when "call_last" then ["E += #{num(ops[2]) + 1};"] + direct_tail(ops[1], num(ops[0])) + [trap(local_target(ops[1]), num(ops[0]))]
      when "call_ext_last" then ["E += #{num(ops[2]) + 1};"] + native_tail(ext_target(ops[1]), num(ops[0]))

      # the stack frame and the heap
      when "allocate" then ["E = bc_allocate(c_p, reg, E, #{num(ops[0])}, 0, #{num(ops[1])});"]
      when "allocate_heap" then ["E = bc_allocate(c_p, reg, E, #{num(ops[0])}, #{heap_words(ops[1])}, #{num(ops[2])});"]
      when "allocate_zero"
        s = num(ops[0])
        ["E = bc_allocate(c_p, reg, E, #{s}, 0, #{num(ops[1])});"] + (1..s).map { |i| "E[#{i}] = NIL;" }
      when "allocate_heap_zero"
        s = num(ops[0])
        ["E = bc_allocate(c_p, reg, E, #{s}, #{heap_words(ops[1])}, #{num(ops[2])});"] + (1..s).map { |i| "E[#{i}] = NIL;" }
      when "test_heap" then ["E = bc_test_heap(c_p, reg, E, #{heap_words(ops[0])}, #{num(ops[1])});"]
      when "deallocate" then ["E += #{num(ops[0]) + 1};"]
      when "trim" then ["{ Eterm cp = E[0]; E += #{num(ops[0])}; E[0] = cp; }"]
      when "init" then ["#{dst(ops[0])} = NIL;"]
      when "init_yregs" then ops[0][1].map { |y| "#{dst(y)} = NIL;" }

      # type tests and comparisons: jump to the label when the test fails
      when "is_integer" then ["if (!is_integer(#{val(ops[1])})) #{fail_to(ops[0])}"]
      when "is_atom" then ["if (!is_atom(#{val(ops[1])})) #{fail_to(ops[0])}"]
      when "is_nil" then ["if (#{val(ops[1])} != NIL) #{fail_to(ops[0])}"]
      when "is_list" then ["{ Eterm v = #{val(ops[1])}; if (!(is_list(v) || is_nil(v))) #{fail_to(ops[0])} }"]
      when "is_nonempty_list" then ["if (!is_list(#{val(ops[1])})) #{fail_to(ops[0])}"]
      when "is_tuple" then ["if (!is_tuple(#{val(ops[1])})) #{fail_to(ops[0])}"]
      when "is_map" then ["if (!is_map(#{val(ops[1])})) #{fail_to(ops[0])}"]
      when "is_float" then ["if (!is_float(#{val(ops[1])})) #{fail_to(ops[0])}"]
      when "is_number" then ["if (!is_number(#{val(ops[1])})) #{fail_to(ops[0])}"]
      when "is_pid" then ["{ Eterm v = #{val(ops[1])}; if (!(is_internal_pid(v) || is_external_pid(v))) #{fail_to(ops[0])} }"]
      when "is_binary" then ["{ Eterm v = #{val(ops[1])}; if (is_not_bitstring(v) || TAIL_BITS(bitstring_size(v)) != 0) #{fail_to(ops[0])} }"]
      when "is_bitstr" then ["if (is_not_bitstring(#{val(ops[1])})) #{fail_to(ops[0])}"]
      when "is_reference" then ["if (is_not_ref(#{val(ops[1])})) #{fail_to(ops[0])}"]
      when "is_port" then ["if (is_not_port(#{val(ops[1])})) #{fail_to(ops[0])}"]
      when "is_boolean" then ["{ Eterm v = #{val(ops[1])}; if (v != am_true && v != am_false) #{fail_to(ops[0])} }"]
      when "test_arity" then ["{ Eterm v = #{val(ops[1])}; if (!(is_tuple(v) && arityval(*tuple_val(v)) == #{num(ops[2])})) #{fail_to(ops[0])} }"]
      when "is_tagged_tuple"
        ["{ Eterm v = #{val(ops[1])}; if (!(is_tuple(v) && arityval(*tuple_val(v)) == #{num(ops[2])} && tuple_val(v)[1] == #{val(ops[3])})) #{fail_to(ops[0])} }"]
      when "is_eq_exact" then ["if (!EQ(#{val(ops[1])}, #{val(ops[2])})) #{fail_to(ops[0])}"]
      when "is_ne_exact" then ["if (EQ(#{val(ops[1])}, #{val(ops[2])})) #{fail_to(ops[0])}"]
      when "is_eq" then ["if (!CMP_EQ(#{val(ops[1])}, #{val(ops[2])})) #{fail_to(ops[0])}"]
      when "is_ne" then ["if (CMP_EQ(#{val(ops[1])}, #{val(ops[2])})) #{fail_to(ops[0])}"]
      when "is_lt", "is_ge"
        a = val(ops[1])
        b = val(ops[2])
        op = name == "is_lt" ? "<" : ">="
        cmp = name == "is_lt" ? "CMP_LT(a, b)" : "CMP_GE(a, b)"
        ["{ Eterm a = #{a}, b = #{b}; if (#{small2('a', 'b')}) { if (!((Sint) a #{op} (Sint) b)) #{fail_to(ops[0])} } else if (!#{cmp}) #{fail_to(ops[0])} }"]

      # funs
      when "is_function" then ["if (!is_any_fun(#{val(ops[1])})) #{fail_to(ops[0])}"]
      when "is_function2"
        if %i[u i].include?(ops[2][0])
          ["if (!is_function2(#{val(ops[1])}, #{ops[2][1]})) #{fail_to(ops[0])}"]
        else
          # the arity is a term (a register): erl_is_function answers true, false, or badarg for one that is not a small integer
          ["{ Eterm r; c_p->stop = E; r = erl_is_function(c_p, #{val(ops[1])}, #{val(ops[2])}); E = c_p->stop; if (r != am_true) #{fail_to(ops[0])} }"]
        end
      when "make_fun3"
        i = num(ops[0])
        fe = @bf.funs.fetch(i)
        env = ops[2][1]
        arity = fe[1] - fe[4]
        l = ["{ ErlFunThing *funp = (ErlFunThing *) bc_hp(c_p, ERL_FUN_SIZE + #{env.size});",
             "  Eterm env[#{[env.size, 1].max}]; Eterm f;"]
        env.each_with_index { |e, k| l << "  env[#{k}] = #{val(e)};" }
        l << "  funp->thing_word = MAKE_FUN_HEADER(#{arity}, #{env.size}, 0);"
        l << "  funp->entry.fun = #{@p}fe[#{i}];"
        env.each_index { |k| l << "  funp->env[#{k}] = env[#{k}];" }
        l << "  f = make_fun(funp); #{dst(ops[1])} = f; }"
        l
      when "send"
        k = resume_point
        ["E[0] = (Eterm) #{@p}sa#{@idx}[#{k}];",
         "{ Eterm r; c_p->stop = E; c_p->fcalls--; r = erl_send(c_p, reg[0], reg[1]); E = c_p->stop;",
         "  if (is_non_value(r)) { if (c_p->freason != TRAP) { c_p->current = NULL; BC_MARK(E, #{errstub}); } c_p->stop = E; return THE_NON_VALUE; }",
         "  reg[0] = r; E[0] = NIL; }",
         "R#{k}:;"]
      when "apply", "apply_last"
        arity = num(ops[0])
        k = resume_point if name == "apply"
        l = []
        l << "E[0] = (Eterm) #{@p}sa#{@idx}[#{k}];" if k
        l << "{ const Export *ep; c_p->stop = E; ep = fixed_apply(c_p, reg, #{arity}, NULL, 0); E = c_p->stop;"
        l << "  if (ep == NULL) BC_APPLY_ERROR(#{errstub});"
        l << "  #{name == 'apply_last' ? "E += #{num(ops[1]) + 1};" : ''}"
        l.concat((k ? native_call("ep->dispatch.addresses[erts_active_code_ix()]", arity, k) : native_tail("ep->dispatch.addresses[erts_active_code_ix()]", arity)).map { |x| "  #{x}" })
        l << "}"
        l
      when "call_fun", "call_fun2"
        k = resume_point
        if name == "call_fun2"
          arity = num(ops[1])
          pre = ["reg[#{arity}] = #{val(ops[2])};"]
        else
          arity = num(ops[0])
          pre = []
        end
        pre + ["E[0] = (Eterm) #{@p}sa#{@idx}[#{k}];",
               "{ ErtsCodePtr next; Uint nf = is_any_fun(reg[#{arity}]) ? fun_num_free((ErlFunThing *) fun_val(reg[#{arity}])) : 0; /* call_fun puts the environment over reg[#{arity}], the fun itself */",
               "  c_p->stop = E; next = call_fun(c_p, #{arity}, reg, THE_NON_VALUE); E = c_p->stop;",
               "  if (next == NULL) { c_p->stop = E; return THE_NON_VALUE; }",
               "  if (bc_native(next) && depth < BC_MAX_DEPTH && c_p->fcalls > 0) {",
               "    Eterm r; c_p->fcalls--; c_p->stop = E; r = bc_native_call(c_p, reg, next, depth + 1);",
               "    if (is_non_value(r)) return r;",
               "    reg[0] = r; E = c_p->stop; E[0] = NIL; goto R#{k}; }",
               "  c_p->stop = E; c_p->i = next; c_p->arity = #{arity} + nf; c_p->freason = TRAP; return THE_NON_VALUE; }",
               "R#{k}:;"]

      # selection
      when "select_val"
        select_val(ops)
      when "select_tuple_arity"
        pairs = ops[2][1].each_slice(2).to_a
        l = ["{ Eterm v = #{val(ops[0])}; Uint ar = arityval(*tuple_val(v));"]
        if pairs.size >= 3
          l << "  switch (ar) {"
          pairs.each { |v, f| l << "  case #{num(v)}: #{fail_to(f)}" }
          l << "  default: #{fail_to(ops[1])} }"
        else
          pairs.each { |v, f| l << "  if (ar == #{num(v)}) #{fail_to(f)}" }
          l << "  #{fail_to(ops[1])}"
        end
        l << "}"
        l

      # data
      when "get_list"
        ["{ Eterm *l = list_val(#{val(ops[0])}); Eterm hd = CAR(l), tl = CDR(l); #{dst(ops[1])} = hd; #{dst(ops[2])} = tl; }"]
      when "get_hd" then ["#{dst(ops[1])} = CAR(list_val(#{val(ops[0])}));"]
      when "get_tl" then ["#{dst(ops[1])} = CDR(list_val(#{val(ops[0])}));"]
      when "put_list"
        ["{ Eterm *hp = bc_hp(c_p, 2); hp[0] = #{val(ops[0])}; hp[1] = #{val(ops[1])}; #{dst(ops[2])} = make_list(hp); }"]
      when "get_tuple_element" then ["#{dst(ops[2])} = tuple_val(#{val(ops[0])})[#{num(ops[1]) + 1}];"]
      when "set_tuple_element" then ["tuple_val(#{val(ops[1])})[#{num(ops[2]) + 1}] = #{val(ops[0])};"]
      when "put_tuple2"
        elems = ops[1][1]
        l = ["{ Eterm *hp = bc_hp(c_p, #{elems.size + 1}); hp[0] = make_arityval(#{elems.size});"]
        elems.each_with_index { |e, i| l << "  hp[#{i + 1}] = #{val(e)};" }
        l << "  #{dst(ops[0])} = make_tuple(hp); }"
        l

      # arithmetic: + - * on small integers inline, the rest through erts's arithmetic functions
      when "bif0" then generic_bif(nil, num(ops[0]), [], ops[1])
      when "bif1" then generic_bif(ops[0], num(ops[1]), [ops[2]], ops[3])
      when "bif2" then generic_bif(ops[0], num(ops[1]), [ops[2], ops[3]], ops[4])
      when "gc_bif1"
        imp = @bf.imports.fetch(num(ops[2]))
        return length_loop(ops, num(ops[2])) if @bf.atom_name(imp[0]) == "erlang" && @bf.atom_name(imp[1]) == "length"

        generic_bif(ops[0], num(ops[2]), [ops[3]], ops[4])
      when "gc_bif3" then generic_bif(ops[0], num(ops[2]), [ops[3], ops[4], ops[5]], ops[6])

      when "gc_bif2"
        imp = @bf.imports.fetch(num(ops[2]))
        mod = @bf.atom_name(imp[0])
        fun = @bf.atom_name(imp[1])
        return generic_bif(ops[0], num(ops[2]), [ops[3], ops[4]], ops[5]) unless mod == "erlang" && ARITH.key?(fun)

        _n, slow, sym = ARITH[fun]
        fail = ops[0][1].zero? ? "BC_BIF_ERROR(#{@p}imp[#{num(ops[2])}], a, b, #{errstub});" : fail_to(ops[0])
        fast = if sym == "*"
                 "Sint x; if (!__builtin_mul_overflow(signed_val(a), signed_val(b), &x) && x >= MIN_SMALL && x <= MAX_SMALL) { #{dst(ops[5])} = make_small(x); break; }"
               else
                 "Sint x = signed_val(a) #{sym} signed_val(b); if (x >= MIN_SMALL && x <= MAX_SMALL) { #{dst(ops[5])} = make_small(x); break; }"
               end
        [
          "{ Eterm a = #{val(ops[3])}, b = #{val(ops[4])};",
          "  do {",
          "    if (is_small(a) && is_small(b)) { #{fast} }",
          "    { Eterm r; c_p->stop = E; r = #{slow}(c_p, a, b); E = c_p->stop;",
          "      if (is_non_value(r)) { #{fail} }",
          "      #{dst(ops[5])} = r; }",
          "  } while (0); }"
        ]

      # binary matching
      when "bs_start_match3", "bs_start_match4"
        if name == "bs_start_match3"
          fail, bin, live, dest = ops[0], ops[1], num(ops[2]), ops[3]
        else
          fail, live, bin, dest = ops[0], num(ops[1]), ops[2], ops[3]
          if fail[0] == :a && @bf.atom_name(fail[1]) == "resume" # a context that is already one: nothing to do
            return dst(dest) == val(bin) ? [] : ["#{dst(dest)} = #{val(bin)};"]
          end
        end
        no_fail = fail[0] == :a # no_fail: the compiler knows it is a binary
        bad = no_fail ? "{ c_p->fvalue = ctx; BC_RAISE(BADMATCH, #{errstub}); }" : fail_to(fail)
        ["{ Eterm ctx = #{val(bin)}, out;",
         "  if (!bc_start_match(c_p, reg, &E, #{live}, ctx, &out)) #{bad}",
         "  #{dst(dest)} = out; }"]
      when "bs_get_position" then ["#{dst(ops[1])} = make_small(BC_SB(#{val(ops[0])})->start);"]
      when "bs_set_position" then ["BC_SB(#{val(ops[0])})->start = unsigned_val(#{val(ops[1])});"]
      when "bs_get_tail"
        ["{ Eterm ctx = #{val(ops[0])}; E = bc_gc_preserve(c_p, reg, E, BUILD_SUB_BITSTRING_HEAP_NEED, #{num(ops[2])}, &ctx);",
         "  { ErlSubBits *sb = BC_SB(ctx); Eterm b = bc_sub_bits(c_p, sb, sb->start, sb->end - sb->start); #{dst(ops[1])} = b; } }"]
      when "bs_test_tail2" then ["if (BC_SB(#{val(ops[1])})->end - BC_SB(#{val(ops[1])})->start != #{num(ops[2])}) #{fail_to(ops[0])}"]
      when "bs_test_unit" then ["if ((BC_SB(#{val(ops[1])})->end - BC_SB(#{val(ops[1])})->start) % #{num(ops[2])}) #{fail_to(ops[0])}"]
      when "bs_skip_bits2"
        sz = ops[2]
        if sz[0] == :a && @bf.atom_name(sz[1]) == "all"
          ["{ ErlSubBits *sb = BC_SB(#{val(ops[1])}); if ((sb->end - sb->start) % #{num(ops[3])}) #{fail_to(ops[0])} sb->start = sb->end; }"]
        else
          ["{ ErlSubBits *sb = BC_SB(#{val(ops[1])}); Uint bits;",
           "  if (!bc_field_bits(#{val(sz)}, #{num(ops[3])}, &bits) || sb->start + bits > sb->end) #{fail_to(ops[0])}",
           "  sb->start += bits; }"]
        end
      when "bs_get_binary2"
        sz = ops[3]
        live = num(ops[2])
        l = ["{ Eterm ctx = #{val(ops[1])}; Eterm r; Uint bits = 0;"]
        if sz[0] == :a && @bf.atom_name(sz[1]) == "all"
          l << "  E = bc_gc_preserve(c_p, reg, E, BUILD_SUB_BITSTRING_HEAP_NEED, #{live}, &ctx);"
          l << "  { ErlSubBits *sb = BC_SB(ctx); if ((sb->end - sb->start) % #{num(ops[4])}) #{fail_to(ops[0])} c_p->stop = E; r = erts_bs_get_binary_all_2(c_p, sb); }"
        else
          l << "  if (!bc_field_bits(#{val(sz)}, #{num(ops[4])}, &bits)) #{fail_to(ops[0])}"
          l << "  E = bc_gc_preserve(c_p, reg, E, BUILD_SUB_BITSTRING_HEAP_NEED, #{live}, &ctx);"
          l << "  c_p->stop = E; r = erts_bs_get_binary_2(c_p, bits, BC_SB(ctx));"
          l << "  if (is_non_value(r)) #{fail_to(ops[0])}"
        end
        l << "  #{dst(ops[6])} = r; }"
        l
      when "bs_get_integer2"
        live = num(ops[2])
        ["{ Eterm ctx = #{val(ops[1])}; Eterm r; Uint bits; Uint flags = #{flags_expr(ops[5])};",
         "  if (!bc_field_bits(#{val(ops[3])}, #{num(ops[4])}, &bits)) #{fail_to(ops[0])}",
         "  if (bits >= SMALL_BITS) {",
         "    ErlSubBits *sb = BC_SB(ctx);",
         "    if (sb->end - sb->start < bits) #{fail_to(ops[0])}",
         "    E = bc_gc_preserve(c_p, reg, E, 1 + WSIZE(NBYTES(bits)), #{live}, &ctx);",
         "  }",
         "  c_p->stop = E; r = erts_bs_get_integer_2(c_p, bits, flags, BC_SB(ctx));",
         "  if (is_non_value(r)) #{fail_to(ops[0])}",
         "  #{dst(ops[6])} = r; }"]
      when "bs_get_utf8", "bs_skip_utf8"
        dest = name == "bs_get_utf8" ? ops[4] : nil
        ["{ Eterm r = bc_get_utf8(BC_SB(#{val(ops[1])})); if (is_non_value(r)) #{fail_to(ops[0])}#{dest ? " #{dst(dest)} = r;" : ""} }"]
      when "bs_match" then bs_match(ops[0], ops[1], ops[2][1])
      when "bs_create_bin" then bs_create_bin(ops)
      when "bs_init_writable" then ["c_p->stop = E; reg[0] = erts_bs_init_writable(c_p, reg[0]); E = c_p->stop;"]

      # maps and records
      when "put_map_assoc", "put_map_exact"
        pairs = ops[4][1].each_slice(2).to_a
        live = num(ops[3])
        exact = name == "put_map_exact"
        l = ["{ Eterm ops[#{[pairs.size * 2, 1].max}]; Eterm res;"]
        pairs.each_with_index { |(k, v), i| l << "  ops[#{2 * i}] = #{ldr(k)}; ops[#{2 * i + 1}] = #{ldr(v)};" }
        l << "  bc_sort_pairs(reg, E, ops, #{pairs.size});" if pairs.size > 1
        l << "  reg[#{live}] = #{val(ops[1])}; c_p->stop = E;"
        l << "  res = erts_gc_update_map_#{exact ? 'exact' : 'assoc'}(c_p, reg, #{live}, #{pairs.size * 2}, ops); E = c_p->stop;"
        if exact
          l << "  if (is_non_value(res)) { #{ops[0][1].zero? ? "c_p->current = NULL; BC_MARK(E, #{errstub}); c_p->stop = E; return THE_NON_VALUE;" : fail_to(ops[0])} }"
        end
        l << "  #{dst(ops[2])} = res; }"
        l
      when "get_map_elements"
        pairs = ops[2][1].each_slice(2).to_a
        l = ["{ Eterm map = #{val(ops[1])}; Eterm r[#{pairs.size}];"]
        pairs.each_with_index { |(k, _d), i| l << "  r[#{i}] = #{map_get(k, i)}; if (is_non_value(r[#{i}])) #{fail_to(ops[0])}" }
        pairs.each_with_index { |(_k, d), i| l << "  #{dst(d)} = r[#{i}];" }
        l << "}"
        l
      when "has_map_fields"
        keys = ops[2][1]
        ["{ Eterm map = #{val(ops[1])};"] + keys.each_with_index.map { |k, i| "  if (is_non_value(#{map_get(k, i)})) #{fail_to(ops[0])}" } + ["}"]
      when "update_record"
        size = num(ops[1])
        ups = ops[4][1].each_slice(2).to_a
        l = ["{ Eterm *src = tuple_val(#{val(ops[2])}); Eterm *hp = bc_hp(c_p, #{size + 1}); Eterm nv[#{[ups.size, 1].max}];"]
        ups.each_with_index { |(_i, v), k| l << "  nv[#{k}] = #{val(v)};" }
        l << "  sys_memcpy(hp, src, #{size + 1} * sizeof(Eterm));"
        ups.each_with_index { |(i, _v), k| l << "  hp[#{num(i)}] = nv[#{k}];" }
        l << "  #{dst(ops[3])} = make_tuple(hp); }"
        l

      # exceptions
      when "try", "catch" then ["#{dst(ops[0])} = #{catch_tag(ops[1])}; c_p->catches++;"]
      when "try_end" then ["c_p->catches--; #{dst(ops[0])} = NIL;"]
      when "try_case" then ["c_p->catches--; #{dst(ops[0])} = NIL; reg[0] = reg[3];"]
      when "try_case_end" then ["c_p->fvalue = #{val(ops[0])}; BC_RAISE(EXC_TRY_CLAUSE, #{errstub});"]
      when "catch_end" then ["c_p->catches--; #{dst(ops[0])} = NIL; E = bc_catch_end(c_p, reg, E);"]
      when "raise"
        ["{ Eterm trace = #{val(ops[0])}, value = #{val(ops[1])}; c_p->fvalue = value; c_p->ftrace = trace; erts_sanitize_freason(c_p, trace);",
         "  c_p->current = NULL; BC_MARK(E, #{errstub}); c_p->stop = E; return THE_NON_VALUE; }"]
      when "raw_raise"
        ["if (raw_raise(reg[2], reg[0], reg[1], c_p)) { reg[0] = am_badarg; } else { c_p->current = NULL; BC_MARK(E, #{errstub}); c_p->stop = E; return THE_NON_VALUE; }"]
      when "build_stacktrace" then ["c_p->stop = E; reg[0] = build_stacktrace(c_p, reg[0]); E = c_p->stop;"]

      # errors
      when "badrecord" then ["c_p->fvalue = #{val(ops[0])}; BC_RAISE(EXC_BADRECORD, #{errstub});"]
      when "badmatch" then ["c_p->fvalue = #{val(ops[0])}; BC_RAISE(BADMATCH, #{errstub});"]
      when "case_end" then ["c_p->fvalue = #{val(ops[0])}; BC_RAISE(EXC_CASE_CLAUSE, #{errstub});"]
      when "if_end" then ["BC_RAISE(EXC_IF_CLAUSE, #{errstub});"]
      else raise Unsupported, "instruction #{name}"
      end
    end
  end
end
