# frozen_string_literal: true
# Path B: OpenMP (docs/notes/pathb-openmp.md). The front end's IR of a unit compiled with OpenMP (be/nfcxx_omp.h) marks the code
# that other threads run; this makes a function of each piece, which libgomp calls:
#
#   (omp-outline KIND (args ARG...) (body STMT...) (outer (v OP MODE TYPE SIZE ALIGN "name")...) (eh PAD "label" noexcept|none))
#
# KIND parallel: args NUM_THREADS [LIST N]; becomes GOMP_parallel(fn, data, NUM_THREADS, 0), or a call of be/nfcxx_ompnest.c: with the N numbers of
# LIST for the regions inside, and in a program where a region has such a list. KIND task: args IF FLAGS DEPEND PRIORITY; becomes
# GOMP_task(fn, data, 0, size, align, IF, FLAGS, DEPEND, PRIORITY, 0). KIND taskloop: args FLAGS NUM PRIORITY N RANGE; becomes
# GOMP_taskloop, whose tasks each run a part of the iterations 0 to N: libgomp puts its bounds at the start of the data, which the code
# finds in the object RANGE. KIND teams: args NUM_TEAMS THREAD_LIMIT; becomes GOMP_teams_reg. KIND target: args DEPEND DEVICE [THREAD_LIMIT]; becomes
# GOMP_target_ext without anything mapped, which runs fn on the host. fn is NAME._omp_fn.N, a static function of the unit. data is
# an object in the frame of the function around the construct (libgomp copies a task's): the address of each shared variable the
# code uses (MODE shared), the value of each one it gets a copy of (copy; refcopy: of what a reference refers to, whose type, size and
# alignment follow the name; object: a class with a copy constructor, made by the function that
# follows the name; refobject: both), and the ids defined outside.
#
# A slot only the code uses moves to the new function. An unnamed temporary used on both sides is copied; a named slot that is
# used on both sides and is not in the outer list would be a wrong copy, so it is refused.
#
# Exceptions: none leaves the code (OpenMP 5.2, 10.1; gcc ends the program), so the new function is noexcept, the pad of
# the code around the construct is its state 0, and the cleanup chain ends in std::terminate where it would go on outside. Each of
# the two functions keeps the pads and cleanup nodes it reaches.
#
# Usage: ruby scripts/pathb-omp.rb IN.ir > OUT.ir     (a unit without a directive is copied)

class BadIR < StandardError; end

module PathbOmp
  module_function

  TOKEN = /[()]|[$&@]?"(?:[^"\\]|\\.)*"|[^\s()"]+/m
  # forms whose parts are statements, written on lines of their own
  NESTED = { "block" => 1, "then" => 1, "else" => 1, "body" => 1, "step" => 1, "loop" => 1, "if" => 2, "eh-pad" => 4, "omp-outline" => 2 }.freeze
  STMT_LISTS = %w[block then else body step].freeze

  def parse(text)
    stack = [[]]
    text.scan(TOKEN) do |t|
      if t == "(" then stack.push([])
      elsif t == ")"
        raise BadIR, "unbalanced ')'" if stack.size == 1
        f = stack.pop
        stack.last << f
      else stack.last << t
      end
    end
    raise BadIR, "unbalanced '('" if stack.size != 1
    stack[0]
  end

  def head(x) = x.is_a?(Array) ? x[0] : nil
  def flat(x) = x.is_a?(Array) ? "(#{x.map { |y| flat(y) }.join(" ")})" : x

  def nested?(x) = x.is_a?(Array) && (NESTED.key?(head(x)) || x.any? { |y| nested?(y) })

  def show(x, depth, out)
    out << "  " * depth
    unless nested?(x)
      out << flat(x)
      return
    end
    n = NESTED[head(x)] || x.index { |y| nested?(y) } || x.size
    out << "(" << x[0...n].map { |y| flat(y) }.join(" ")
    x[n..].each do |y|
      out << "\n"
      show(y, depth + 1, out)
    end
    out << ")"
  end

  def show_fn(fn)
    out = +"(function #{fn[1]}"
    fn[2..].each do |x|
      out << "\n"
      show(x, 1, out)
    end
    out << ")\n"
  end

  def each_form(x, &blk)
    return unless x.is_a?(Array)
    blk.call(x)
    x.each { |y| each_form(y, &blk) }
  end

  # The scope facts of a slot (--ir-scopes, --ir-fresh) are no use of it.
  FACTS = %w[decl scope-end life-start life-end].freeze

  # without the facts of slots the function does not have
  def drop_facts!(f, code)
    have = f.slots.to_h { |s| ["$#{s[1]}", true] }
    code.each { |c| each_form(c) { |y| y.reject! { |z| FACTS.include?(head(z)) && z[1].is_a?(String) && z[1].start_with?("$") && !have[z[1]] } } }
  end

  # every atom of x that is an operand; the outer list of a construct inside only names operands
  def each_atom(x, &blk)
    if x.is_a?(Array)
      x.each { |y| each_atom(y, &blk) } unless head(x) == "outer" || FACTS.include?(head(x))
    else
      blk.call(x)
    end
  end

  def subst(x, map) = x.is_a?(Array) ? x.map { |y| subst(y, map) } : map.fetch(x, x)

  ATTRS = %w[ret params static weak constructor destructor noinline used section always-inline unchecked system user-system
             eh-types eh-noexcept eh-spec slot].freeze

  # A function taken apart: attrs (the header, slots apart), slots, body statements, pads {id => [cleanup, tids, stub]}, and the
  # cleanup nodes [[label, statements]...] in their order.
  Fn = Struct.new(:name, :attrs, :slots, :body, :pads, :nodes, keyword_init: true)

  def take_apart(form)
    f = Fn.new(name: form[1], attrs: [], slots: [], body: [], pads: {}, nodes: [])
    form[2..].each do |x|
      h = head(x)
      if h == "slot" then f.slots << x
      elsif h == "eh-pad"
        stub = x[4..]
        cut = stub.index { |s| head(s) == "label" } || stub.size
        f.pads[x[1]] = [x[2], x[3], stub[0...cut]]
        stub[cut..].each { |s| head(s) == "label" ? f.nodes << [s[1], [s]] : f.nodes.last[1] << s }
      elsif f.body.empty? && f.pads.empty? && (ATTRS.include?(h) || !x.is_a?(Array)) then f.attrs << x
      else f.body << x
      end
    end
    f
  end

  TERMINATE = [["eval", ["call", "void", "&\"_ZSt9terminatev\""]], ["unreachable"]].freeze
  ENDS = %w[goto return unreachable eh-resume].freeze

  # The pads and nodes f's body reaches stay, the pads numbered from 1.
  def prune!(f)
    pads = {}
    nodes = {}
    at = f.nodes.each_with_index.to_h { |(l, _), i| [l, i] }
    work = [f.body]
    node = lambda do |i|
      next if i.nil? || i >= f.nodes.size || nodes[i]
      nodes[i] = true
      stmts = f.nodes[i][1]
      work << stmts
      node.call(i + 1) unless ENDS.include?(head(stmts.last))
    end
    until work.empty?
      each_form(work.pop) do |x|
        case head(x)
        when "eh-state"
          if x[1] != "0" && !pads[x[1]]
            raise BadIR, "no pad #{x[1]} in #{f.name}" unless f.pads[x[1]]
            pads[x[1]] = true
            work << f.pads[x[1]][2]
          end
        when "goto" then node.call(at[x[1]])
        when "omp-outline"
          e = x.find { |y| head(y) == "eh" }
          (pads[e[1]] ||= (work << f.pads[e[1]][2]; true)) if e[1] != "0"   # its code is still inside f: so are the pads it uses
        end
      end
    end
    f.nodes = f.nodes.each_with_index.select { |_, i| nodes[i] }.map(&:first)
    kept = f.pads.select { |k, _| pads[k] }
    num = kept.keys.each_with_index.to_h { |k, i| [k, (i + 1).to_s] }
    f.pads = kept.to_h { |k, v| [num[k], v] }
    renum = lambda do |x|
      next x unless x.is_a?(Array)
      next ["eh-state", num.fetch(x[1], "0")] if head(x) == "eh-state"
      next ["eh", num.fetch(x[1], "0"), *x[2..]] if head(x) == "eh" && x.size == 4
      x.map { |y| renum.call(y) }
    end
    f.body = f.body.map { |x| renum.call(x) }
    f.pads.transform_values! { |c, t, s| [c, t, s.map { |x| renum.call(x) }] }
    f.nodes = f.nodes.map { |l, s| [l, s.map { |x| renum.call(x) }] }
    raise BadIR, "cleanup code without a pad in #{f.name}" if f.pads.empty? && f.nodes.any?
  end

  def put_together(f)
    pads = f.pads.map { |id, (cl, tids, stub)| ["eh-pad", id, cl, tids, *stub] }
    pads.last.concat(f.nodes.flat_map { |_, s| s }) unless pads.empty?
    ["function", f.name, *f.attrs, *f.slots, *f.body, *pads]
  end

  # ids and their types: (let %K T ...) and the parameters
  def reg_types(f)
    types = {}
    ps = f.attrs.find { |x| head(x) == "params" }
    # a parameter passed in memory is its address
    each_form(ps) { |x| types[x[1]] = head(x[3]) == "byval" ? ["ptr", x[3][1]] : x[3] if head(x) == "param" } if ps
    [f.body, f.pads.values.map(&:last), f.nodes.map(&:last)].each do |code|   # handlers and cleanups define ids too
      each_form(code) { |x| types[x[1]] = x[2] if head(x) == "let" }
    end
    types
  end

  def size_align(type)
    type = type[1] while type.is_a?(Array) && %w[const volatile].include?(head(type))
    return [8, 8] if type.is_a?(Array) && head(type) == "ptr"
    case type
    when "bool", "char", "signed_char", "unsigned_char" then [1, 1]
    when "short", "unsigned_short" then [2, 2]
    when "int", "unsigned_int", "float" then [4, 4]
    when "long", "unsigned_long", "long_long", "unsigned_long_long", "double" then [8, 8]
    else raise BadIR, "an id of type #{flat(type)} used in an OpenMP region"
    end
  end

  # break, continue and return that leave the code
  def leaves?(x, inside = false)
    return false unless x.is_a?(Array)
    h = head(x)
    return true if h == "return" || (!inside && %w[break continue].include?(h))
    x.any? { |y| leaves?(y, inside || h == "loop" || h == "switch") }
  end

  NEST = '"__nfcxx_omp_parallel"'

  class Module_
    attr_reader :nests      # it has a call of NEST

    def initialize(prefix_used)
      @count = 0
      @used = prefix_used
    end

    def fresh(base)
      loop do
        n = "#{base.delete_suffix('"')}._omp_fn.#{@count}\""
        @count += 1
        return n unless @used.include?(n)
      end
    end

    # f (taken apart) without its constructs, and the functions made of them. The innermost is done first: the code around it
    # then has only its call, and names in it still mean what its own outer list says.
    def outline(f)
      track!(f)
      made = []
      top = f.name
      tag = 0
      code_of(f).each { |c| PathbOmp.each_form(c) { |y| y << ["tag", (tag += 1).to_s] if PathbOmp.head(y) == "omp-outline" } }
      while (x = first(code_of(f)))
        while (n = piece(f, x, top)).is_a?(Fn) && (inner = first(code_of(n)))
          x = first(code_of(f)) { |y| y.last == inner.last }
        end
        put_in(f, x, n.is_a?(Fn) ? region(f, x, n, made) : n)
      end
      unless made.empty?
        PathbOmp.prune!(f)
        used = {}
        code_of(f).each { |c| PathbOmp.each_atom(c) { |a| used[a] = true if a.start_with?("$") } }
        f.slots.reject! { |s| !used["$#{s[1]}"] }
        PathbOmp.drop_facts!(f, code_of(f))
      end
      code_of(f).each { |c| PathbOmp.each_form(c) { |y| y.reject! { |z| PathbOmp.head(z) == "omp-directive" } } }
      keep_ids!(f)
      made
    end

    # (omp-track SLOT FLAG): each store to SLOT sets the int FLAG (lastprivate(conditional: x)). (omp-track-ref SLOT FLAG): to the object
    # whose address is in SLOT.
    def track!(f)
      flags = {}
      refs = {}
      code_of(f).each do |c|
        PathbOmp.each_form(c) do |y|
          y.reject! { |z| (to = { "omp-track" => flags, "omp-track-ref" => refs }[PathbOmp.head(z)]) && (to[z[1]] = z[2]) }
        end
      end
      return if flags.empty?
      code_of(f).each do |c|
        PathbOmp.each_form(c) do |y|
          next unless y[0] == "let" && y[3].is_a?(Array)
          from = %w[load load.v].include?(y[3][0]) ? refs[y[3][2]] : y[3][0] == "bitcast" ? flags[y[3][2]] : nil
          flags[y[1]] = from if from
        end
      end
      code_of(f).each do |c|
        PathbOmp.each_form(c) do |y|
          (y.size - 1).downto(0) do |i|
            z = y[i]
            next unless z.is_a?(Array) && (to = { "store" => 2, "store.v" => 2, "copy" => 2, "bfstore" => 3, "bfstore.v" => 3 }[z[0]]) && flags[z[to]]
            y.insert(i + 1, ["store", "int", flags[z[to]], %w[const int 1]])
          end
        end
      end
    end

    def code_of(f) = [f.body, *f.pads.values.map(&:last), *f.nodes.map(&:last)]

    # the first construct in the code, or the first one the block accepts
    def first(code)
      code.each do |c|
        PathbOmp.each_form(c) { |y| return y if PathbOmp.head(y) == "omp-outline" && (!block_given? || yield(y)) }
      end
      nil
    end

    # the statements in x's place
    def put_in(f, x, stmts)
      code_of(f).each do |c|
        PathbOmp.each_form(c) do |y|
          i = y.index { |z| z.equal?(x) }
          return y[i, 1] = stmts if i
        end
      end
      raise BadIR, "a construct is not in #{f.name}"
    end

    # atoms used in f outside the form x; own: the labels of the nodes that x's code reaches, which do not count
    def outside(f, x, own)
      out = {}
      walk = lambda do |y|
        next if y.equal?(x)
        y.is_a?(Array) ? (y.each { |z| walk.call(z) } unless PathbOmp.head(y) == "outer" || FACTS.include?(PathbOmp.head(y))) : (out[y] = true)
      end
      walk.call(f.body)
      f.nodes.each { |l, code| walk.call(code) unless own[l] }
      out
    end

    def refuse(why) = [["unsupported", "openmp", "\"#{why}\""]]

    # the code of construct x of f as a function of its own, with the pads and nodes it reaches; or a refusal
    def piece(f, x, top)
      _, _, _, body, _, eh = x
      body = body[1..]
      return refuse("a jump out of an OpenMP construct") if PathbOmp.leaves?(["block", *body])
      pad, label = eh[1], eh[2]
      n = Fn.new(name: top, attrs: [], slots: [], body: body, pads: f.pads.dup, nodes: f.nodes.map(&:dup))
      # the state around the construct is no state here, and the chain ends where it leaves the construct
      zero = ->(y) { y.is_a?(Array) ? (y == ["eh-state", pad] ? %w[eh-state 0] : y.map { |z| zero.call(z) }) : y }
      n.body = zero.call(n.body) if pad != "0"
      n.nodes.each { |nd| nd[1] = [["label", nd[0]], *TERMINATE] if nd[0] == label || nd[0] == "\"eh.x\"" }
      n.body = n.body.map { |y| inner_pads(y, pad) } if pad != "0"
      PathbOmp.prune!(n)
      labels = {}
      code = code_of(n)
      PathbOmp.each_form(code) { |y| labels[y[1]] = true if PathbOmp.head(y) == "label" }
      PathbOmp.each_form(code) { |y| return refuse("a jump out of an OpenMP construct") if PathbOmp.head(y) == "goto" && !labels[y[1]] }
      n
    end

    # Does task x only read the shared scalar a, whose address nothing takes and which only the code around the task writes? The task then
    # gets its value, as with gcc: programs rely on that where a task reads the variable of the loop that makes the tasks.
    def only_read?(f, x, a, type)
      return false unless a.start_with?("$") && (type.is_a?(String) || PathbOmp.head(type) == "ptr")
      ok = true
      walk = lambda do |y, inside|       # inside: in x, or in a construct that x is not in
        next unless ok && y.is_a?(Array)
        h = y[0]
        next if h == "outer" || PathbOmp::FACTS.include?(h)
        inside = y.equal?(x) || !within?(y, x) if h == "omp-outline" && !inside
        y.each_with_index do |z, i|
          if z == a
            ok &&= (h == "load" && i == 2) || (h == "store" && i == 2 && !inside) || (h == "copy" && i == 3)
          elsif z.is_a?(Array) then walk.call(z, inside)
          end
        end
      end
      walk.call(code_of(f), false)
      ok
    end

    def within?(y, x) = y.equal?(x) || (y.is_a?(Array) && y.any? { |z| within?(z, x) })

    # n (piece) made to take its data from its parameter; the statements that call it
    def region(f, x, n, made)
      _, kind, args, _, outer, eh, = x
      mode = eh[3]
      top = f.name
      code = code_of(n)
      vars = {}
      outer[1..].each { |v| vars[v[1]] ||= v }
      used = {}
      PathbOmp.each_atom(code) { |a| used[a] = true if a =~ /\A(?:\$"|@"|%)/ }
      defs = {}
      PathbOmp.each_form(code) { |y| defs[y[1]] = true if PathbOmp.head(y) == "let" }
      elsewhere = outside(f, x, n.nodes.to_h { |l, _| [l, true] })
      types = PathbOmp.reg_types(f)
      slots = f.slots.to_h { |s| ["$#{s[1]}", s] }
      n.name = fresh(top)
      code.each { |c| PathbOmp.each_form(c) { |y| y.reject! { |z| PathbOmp.head(z) == "omp-directive" } } }
      fields = []         # [operand, how, type, size, align]: how is addr, copy or value
      map = {}            # operand => the object in the new function
      range = kind == "taskloop" ? args[5] : nil
      event = kind == "task" ? args[5] : nil      # detach(EVENT): libgomp writes the event at the start of the data
      used[range] = true if range
      used.each_key do |a|
        v = vars[a]
        if a == range
          fields << [a, :range, slots.fetch(a)[2], 16, 8]
        elsif v && v[2] == "refcopy"
          fields << [a, :ref, v[7], v[8].to_i, v[9].to_i, v[3]]
        elsif v && v[2] == "refobject"
          fields << [a, :refobject, v[8], v[9].to_i, v[10].to_i, [v[3], v[7]]]
        elsif v && v[2] == "object"
          fields << [a, :object, v[3], v[4].to_i, v[5].to_i, v[7]]
        elsif v && v[2] == "shared" && kind == "task" && only_read?(f, x, a, v[3])
          fields << [a, :copy, v[3], v[4].to_i, v[5].to_i]
        elsif v && v[2] != "shared"
          return refuse("the construct takes a copy of `#{v[6].delete('"')}`, whose class has a constructor, destructor or copy operation of its own: name it in `firstprivate` or `shared`") if v[2] == "nocopy"
          fields << [a, :copy, v[3], v[4].to_i, v[5].to_i]
        elsif a.start_with?("@") then next
        elsif a.start_with?("%")
          next if defs[a]
          t = types.fetch(a) { raise BadIR, "#{a} is not defined in #{f.name}" }
          fields << [a, :value, t, *PathbOmp.size_align(t)]
        elsif v then fields << [a, :addr, ["ptr", v[3]], 8, 8]
        else
          s = slots.fetch(a) { raise BadIR, "no slot #{a} in #{f.name}" }
          if elsewhere[a] && !a.start_with?("$\"eh.")
            return refuse("the variable #{a.delete('$"')} around an OpenMP construct is not in a scope of the function") unless a =~ /\A\$"(tmp|__nfcxx_omp_v)(\.\d+)?"\z/
            fields << [a, :copy, s[2], s[3].to_i, s[4].to_i]
          else
            n.slots << s
          end
        end
      end

      ids = [types.keys, defs.keys].flatten.map { |k| k.delete_prefix("%").to_i }.max.to_i
      @next_id = [@next_id.to_i, ids].max
      arg = id            # the new function's parameter: the data (a fresh id: %0 can be a value of the code)
      off = 0
      total_align = 8
      before = []
      entry = []
      objects = []
      data = "\"omp.data.#{@count - 1}\""
      fields << [event, :room, "unsigned_long", 8, 8] if event && fields.none? { |fd| fd[0] == event }
      fields.sort_by! { |fd| fd[0] == event ? -2000 : fd[1] == :range ? -1000 : -fd[4] }
      fields.each do |a, how, t, size, align, ref|
        off = (off + align - 1) / align * align
        total_align = [total_align, align].max
        p1 = id
        before << ["let", p1, ["ptr", t], ["offset", "$#{data}", off.to_s]]
        if how == :range
          before.pop
          p2 = id
          entry << ["let", p2, ["ptr", t], ["offset", arg, off.to_s]]
          n.slots << slots[a]
          entry << ["copy", size.to_s, a, p2, align.to_s]
        elsif how == :room then before.pop
        elsif how == :ref
          from = id
          before << ["let", from, ref, ["load", ref, a]] << ["copy", size.to_s, p1, from, align.to_s]
          p2 = id
          entry << ["let", p2, ["ptr", t], ["offset", arg, off.to_s]]
          object = "omp.copy.#{p2.delete('%')}"
          local = a.start_with?("$") ? a : "$\"#{object}.ref\""
          n.slots << ["slot", "\"#{object}\"", t, size.to_s, align.to_s] << ["slot", local.delete_prefix("$"), ref, "8", "8"]
          entry << ["copy", size.to_s, "$\"#{object}\"", p2, align.to_s] << ["store", ref, local, "$\"#{object}\""]
          map[a] = local if local != a
        elsif how == :refobject     # the same for what a reference refers to: the task has a reference to its copy
          before.pop
          from, p2 = id, id
          before << ["let", from, ref[0], ["load", ref[0], a]]
          entry << ["let", p2, ["ptr", t], ["offset", arg, off.to_s]]
          local = a.start_with?("$") ? a : "$\"omp.copy.#{p2.delete('%')}.ref\""
          n.slots << ["slot", local.delete_prefix("$"), ref[0], "8", "8"]
          entry << ["store", ref[0], local, p2]
          map[a] = local if local != a
          objects << [off, t, ref[1], from]
        elsif how == :object     # libgomp's copy function makes it, from the address that is there before (copy_fn)
          before.pop
          p2 = id
          entry << ["let", p2, ["ptr", t], ["offset", arg, off.to_s]]
          map[a] = p2
          objects << [off, t, ref, a]
        elsif how == :copy
          p2 = id
          entry << ["let", p2, ["ptr", t], ["offset", arg, off.to_s]]
          local = a.start_with?("$") ? a : "$\"omp.copy.#{p2.delete('%')}\""
          n.slots << ["slot", local.delete_prefix("$"), t, size.to_s, align.to_s]
          before << ["copy", size.to_s, p1, a, align.to_s]
          entry << ["copy", size.to_s, local, p2, align.to_s]
          map[a] = local if local != a
        else
          before << ["store", t, p1, a]
          p2 = id
          entry << ["let", p2, ["ptr", t], ["offset", arg, off.to_s]]
          r = id
          entry << ["let", r, t, ["load", t, p2]]
          map[a] = r
        end
        off += size
      end
      copy_from = objects.map do |at, t, fn, a|
        off = (off + 7) / 8 * 8
        p1 = id
        before << ["let", p1, ["ptr", ["ptr", t]], ["offset", "$#{data}", off.to_s]] << ["store", ["ptr", t], p1, a]
        off += 8
        [at, t, fn, off - 8]
      end
      size = (off + total_align - 1) / total_align * total_align
      PathbOmp.drop_facts!(n, code_of(n))
      n.body = entry + PathbOmp.subst(n.body, map)
      n.pads.transform_values! { |c, t, s| [c, t, PathbOmp.subst(s, map)] }
      n.nodes = n.nodes.map { |l, s| [l, PathbOmp.subst(s, map)] }
      n.attrs = [%w[ret void], ["params", ["param", arg, "\"omp.data\"", %w[ptr void]]], ["static"],
                 *f.attrs.select { |y| %w[unchecked system user-system eh-types].include?(PathbOmp.head(y)) }]
      n.attrs << ["eh-noexcept"] if mode == "noexcept"
      keep_ids!(n)
      made << n
      ptr = ["null", %w[ptr void]]
      unless fields.empty?
        f.slots << ["slot", data, ["array", size.to_s, "unsigned_char"], size.to_s, total_align.to_s]
        ptr = "$#{data}"
      end
      fn = "&#{n.name}"
      null = ["null", %w[ptr void]]
      copier = null
      unless copy_from.empty?
        made << copy_fn(n, copy_from, size, total_align)
        copier = "&#{made.last.name}"
      end
      ext = ["const", "long", size.to_s], ["const", "long", total_align.to_s]
      call = case kind
             when "parallel" then [args[2] ? "__nfcxx_omp_parallel_list" : "GOMP_parallel", fn, ptr, args[1], %w[const unsigned_int 0], *args[2..]]
             when "teams" then ["GOMP_teams_reg", fn, ptr, args[1], args[2], %w[const unsigned_int 0]]
             when "target"
               none = "\"omp.args.#{@count - 1}\""       # its list of arguments: the thread limit, for any device, and the end
               limit = args[3] ? [["const", "long", ((2 << 8) | (1 << 7)).to_s], args[3]] : []
               f.slots << ["slot", none, ["array", (limit.size + 1).to_s, "long"], (8 * (limit.size + 1)).to_s, "8"]
               [*limit, %w[const long 0]].each_with_index do |v, k|
                 before << ["let", at = id, %w[ptr long], ["offset", "$#{none}", (8 * k).to_s]] << ["store", "long", at, v]
               end
               ["GOMP_target_ext", args[2], fn, %w[const unsigned_long 0], ptr, null, null, %w[const unsigned_int 0], args[1], "$#{none}"]
             when "taskloop"
               ["GOMP_taskloop", fn, ptr, copier, *ext, args[1], args[2], args[3], %w[const long 0], args[4], %w[const long 1]]
             else ["GOMP_task", fn, ptr, copier, *ext, args[1], args[2], args[3], args[4], event || null]
             end
      go = ->(name) { ["eval", ["call", "void", "&\"#{name}\"", *call[1..]]] }
      return before << go[call[0]] if call[0] != "GOMP_parallel"
      @nests = true
      type = ["ptr", ["fn", "void", []]]
      before << ["let", nest = id, "bool", ["ne", type, "&#{NEST}", ["null", type]]] << ["if", nest, ["then", go[NEST.delete('"')]], ["else", go[call[0]]]]
      before
    end

    # The function that makes a task's data out of the one in the frame: the bytes, and the objects of classes by their constructors.
    def copy_fn(n, objects, size, align)
      to, from = id, id
      body = [["copy", size.to_s, to, from, align.to_s]]
      objects.each do |at, t, fn, ptr|
        a, b, c, d = id, id, id, id
        body << ["let", a, ["ptr", t], ["offset", to, at.to_s]] << ["let", b, ["ptr", ["ptr", t]], ["offset", from, ptr.to_s]] <<
          ["let", c, ["ptr", t], ["load", ["ptr", t], b]] << ["let", d, %w[ptr void], ["offset", c, "0"]] << ["eval", ["call", "void", fn, a, d]]
      end
      attrs = [%w[ret void], ["params", ["param", to, "\"omp.to\"", %w[ptr void]], ["param", from, "\"omp.from\"", %w[ptr void]]], ["static"],
               *n.attrs.select { |y| %w[unchecked system user-system eh-types eh-noexcept].include?(PathbOmp.head(y)) }]
      Fn.new(name: "#{n.name.delete_suffix('"')}.copy\"", attrs: attrs, slots: [], body: body, pads: {}, nodes: [])
    end

    def id = "%#{@next_id += 1}"

    def label?(x)
      PathbOmp.each_form(x) { |y| return true if PathbOmp.head(y) == "label" }
      false
    end

    # A construct holds ids over its statement (a loop's bounds, the addresses of the data), and when that has a label (a
    # handler, or where one goes on to), their definitions are not on every path to what follows it. Such an id gets a slot:
    # stored at its definition, loaded where it is used.
    def keep_ids!(f)
      return unless label?(code_of(f))
      types = PathbOmp.reg_types(f)
      code_of(f).each { |c| PathbOmp.each_form(c) { |y| types.delete(y[1]) if PathbOmp.head(y) == "set" } }
      f.attrs.each { |y| PathbOmp.each_form(y) { |z| types.delete(z[1]) if PathbOmp.head(z) == "param" } }
      ids = types.keys.map { |k| k.delete_prefix("%").to_i }.max.to_i
      @next_id = [@next_id.to_i, ids].max
      kept = {}
      code_of(f).each { |c| in_list(c, {}, types, kept, false) }
      return if kept.empty?
      kept.each_key do |a|
        kept[a] = "$\"omp.id.#{a.delete("%")}\""
        f.slots << ["slot", kept[a].delete_prefix("$"), types[a], *PathbOmp.size_align(types[a]).map(&:to_s)]
      end
      f.body = in_list(f.body, {}, types, kept, true)
      f.pads.transform_values! { |c, t, s| [c, t, in_list(s, {}, types, kept, true)] }
      f.nodes = f.nodes.map { |l, s| [l, in_list(s, {}, types, kept, true)] }
    end

    # a statement list; env: the ids whose definition is on every path to here => their names. An id without one is put in
    # kept, and with emit it is loaded from its slot.
    def in_list(list, env, types, kept, emit)
      start = env.dup
      out = []
      list.each do |x|
        h = PathbOmp.head(x)
        if h == "label" then env.clear
        elsif %w[case default].include?(h) then env.replace(start)
        end
        lists = %w[loop if switch].include?(h) || PathbOmp::STMT_LISTS.include?(h)
        first = lists ? (h == "if" || h == "switch" ? 2 : 1) : x.size
        def_ = h == "let" ? x[1] : nil
        PathbOmp.each_atom(def_ ? x[2..] : x[0...first]) do |a|
          next if !a.start_with?("%") || env[a] || !types[a]
          kept[a] ||= true
          env[a] = a
          next unless emit
          env[a] = id
          out << ["let", env[a], types[a], ["load", types[a], kept[a]]]
        end
        y = emit ? PathbOmp.subst(x[0...first], env) : x[0...first]
        if lists
          jumps = label?(x)
          inner = h == "loop" && jumps ? {} : env
          y += if h == "loop" || h == "if" then x[first..].flat_map { |z| in_list([z], inner.dup, types, kept, emit) }
               else in_list(x[first..], h == "switch" ? inner.dup : inner, types, kept, emit)
               end
          env.clear if jumps
        end
        out << y
        next unless def_
        env[def_] = def_
        out << ["store", types[def_], kept[def_], def_] if emit && kept[def_]
      end
      out
    end

    # a construct inside whose code around is in the state that is now 0
    def inner_pads(y, pad)
      return y unless y.is_a?(Array)
      return ["eh", "0", *y[2..]] if y[0] == "eh" && y.size == 4 && y[1] == pad
      y.map { |z| inner_pads(z, pad) }
    end
  end

  def unit(text)
    # a directive of the file, not of a function: nothing after this would look at it
    raise BadIR, $1 if text =~ /^\(unsupported openmp "((?:[^"\\]|\\.)*)"\)/
    return text unless text.include?("(omp-directive)")
    # one top-level form starts at the start of a line
    parts = text.split(/^(?=\()/)
    names = {}
    parts.each { |p| names[$1] = true if p =~ /\A\(function ("(?:[^"\\]|\\.)*")/ }
    m = Module_.new(names)
    parts = parts.flat_map do |p|
      next [p] unless p.start_with?("(function ") && p.include?("(omp-directive)")
      tail = p[/\s*\z/]
      # the module's closing parenthesis is not on a function's line
      forms = parse(p)
      raise BadIR, "more than one form in a function's text" if forms.size != 1
      f = take_apart(forms[0])
      out = [f, *m.outline(f)].map { |g| show_fn(put_together(g)) }
      out[-1] = out[-1].chomp + tail
      out.map { |o| o.end_with?("\n") ? o : "#{o}\n" }
    end
    parts.insert(parts.index { |p| p.start_with?("(function ") }, "(declare #{NEST} (weak))\n") if m.nests
    parts.join
  end
end

if $PROGRAM_NAME == __FILE__
  begin
    $stdout.write(PathbOmp.unit(File.binread(ARGV.fetch(0)).force_encoding("UTF-8")))
  rescue BadIR => e
    warn "pathb-omp: #{e.message}"
    exit 1
  end
end
