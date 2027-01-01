#!/usr/bin/env ruby
# Translate borrow-checked Path B IR to pure Lean definitions (docs/notes/pathb-lean.md): the functions of a C++ or a
# Rust program, through the front end that feeds scripts/pathb-borrowck.rb. Nothing is written for a module the checker
# does not accept. Undefined behaviour and panics are failures of the result, so a theorem that a function returns a
# value also says the run has none.
#   scripts/pathb-to-lean.rb prog.cpp|prog.rs [-o out.lean] [--namespace NAME] [--std STD]
#   scripts/pathb-to-lean.rb --ir prog.ir --lang c++|rust [...]      an IR dump (for Rust, lowered with --values)
# Exit status: 0 written, 1 a borrow or front end error, 3 the checker refused the module, 4 usage or tool failure.
# A function outside the supported subset is left out, with a comment that says why; so is each caller of it.
#
# Needs scripts/setup-pathb.sh, and scripts/setup-mrustc.sh for Rust.

require "set"
require "open3"
require "fileutils"
require "tmpdir"
require_relative "lean-cfg"
require_relative "../tools/pathb-proof/lib/ir_parse"

module PathbLean
  class Refused < StandardError; end

  def self.refuse(why)
    raise Refused, why
  end

  Sym = PathbProof::Sym
  Str = PathbProof::Str

  # IR integer type => [Lean type, bits, signed]
  INTS = [8, 16, 32, 64].flat_map do |w|
    [["s#{w}", ["Int#{w}", w, true]], ["u#{w}", ["UInt#{w}", w, false]]]
  end.to_h.freeze

  COMPARE = { "eq" => "==", "ne" => "!=", "lt" => "<", "le" => "≤", "gt" => ">", "ge" => "≥" }.freeze
  WRAPPING = { "wadd" => "+", "wsub" => "-", "wmul" => "*", "and" => "&&&", "or" => "|||", "xor" => "^^^" }.freeze
  # Signed overflow of C++ (NFCXX_IR_OVERFLOW=trap). Below the width of `int` C++ computes in `int` and converts the
  # result, which is defined, so those are wrapping.
  CHECKED = { "cadd" => ["add", "+"], "csub" => ["sub", "-"], "cmul" => ["mul", "*"],
              "nadd" => ["add", "+"], "nsub" => ["sub", "-"], "nmul" => ["mul", "*"] }.freeze

  LEAN_WORDS = %w[at by do else end from fun have if in let match mut open show then where with for return def theorem
                  structure class instance namespace section import export local private protected partial unsafe
                  macro syntax notation deriving extends Type Prop Sort pure ok fail].to_set.freeze

  def self.lean_name(name)
    name.match?(/\A[A-Za-z_]\w*\z/) && !LEAN_WORDS.include?(name) ? name : "«#{name}»"
  end

  def self.head(node)
    node.is_a?(Array) && !node.empty? ? node[0].to_s : nil
  end

  def self.text(node)
    node.is_a?(Str) ? node.value : node.to_s
  end

  # Path B mangles a Rust item of the program as ...3bin<length><name>...
  def self.rust_name(sym)
    m = sym.match(/3bin(\d+)/) or return nil
    sym[m.end(0), m[1].to_i]
  end

  # The types of a module: "bool", "void", a key of INTS, or "S:<name>" for a struct; the layouts of the structs
  # (`borrow-layout`, which both front ends write for the checker).
  class Types
    Field = Struct.new(:name, :offset, :type)
    # `refs` are the fields of a Rust struct that hold references: they are followed like pointer variables, and are no
    # part of the value.
    Layout = Struct.new(:lean, :size, :fields, :bytes, :refs)
    BOX = /\AZRG\dcF10alloc0_0_05boxed3Box/

    SLICE = "&[]"

    # The layout a struct's name in the IR stands for.
    def layout_name(name)
      @fat.include?(name) ? SLICE : name
    end

    FAT = /\A&(mut |move )?\[.*\]\z/

    def struct_of(node)
      PathbLean.text(node[1]) if PathbLean.head(node) == "struct"
    end

    # In a Rust program, the types whose layout is the program's: its own, tuples, Option and Result. The checker's
    # IR gives a library type a model of it.
    def own_type?(name)
      @modelled.include?(name) || name.match?(/\A(ZR[A-Z]*G\d+cD3bin|ZRTT|ZRG\dcE9core0_0_06(option6Option|result6Result))/)
    end

    # The type of a field found by its use, not declared by the layout.
    Keyed = Struct.new(:key)
    # In a field path, an array element chosen at run time: the variable holding the checked index.
    Dyn = Struct.new(:var)

    attr_reader :structs, :used

    def initialize(forms, data, lang, names)
      @data = data
      @lang = lang
      @structs = {}
      @used = []
      @modelled = []
      @fat = []
      taken = Set.new
      forms.each do |f|
        next unless PathbLean.head(f) == "borrow-layout"

        name = PathbLean.text(f[1][1])
        short = (lang == "rust" ? PathbLean.rust_name(name) || name[/6(?:option6(Option)|result6(Result))/, 1] || name[/6result6(Result)/, 1] : name) || name
        fields = f[4..].map { |x| Field.new(PathbLean.text(x[1]), x[2].to_s.to_i, x[3]) }
        # The checker's model of a Box of a sized value: the value, and a word for the allocation that nothing reads.
        box = lang == "rust" && name.start_with?(BOX) && fields.size == 2 && struct_of(fields[1].type) == "nfcxx.box"
        if box
          fields = [Field.new("val", 0, fields[0].type)]
          short = "Box_#{short == name ? 'value' : short}"
        end
        # The two words of a slice reference.
        fat = lang == "rust" && name.match?(FAT) && fields.map(&:name) == %w[ptr len]
        # Every slice reference has the same two words, and one is copied into another of a different type (`&mut [T]`
        # reborrowed as `&[T]`): they are one record, of the length, here.
        if fat && @structs.key?(SLICE)
          @structs[name] = @structs[SLICE]
          @fat << name
          @modelled << name
          next
        end
        short = "Slice" if fat
        name, real_name = SLICE, name if fat
        short = short.gsub(/[^A-Za-z0-9_]/, "_")
        short = "#{short}_#{taken.size}" if taken.include?(short)
        taken << short
        # An enum's layout says only how many bytes it is. It becomes a record of the parts the program uses: the tag
        # and each payload, by offset and type.
        bytes = fields.size == 1 && fields[0].name == "<bytes>"
        @structs[name] = Layout.new(PathbLean.lean_name(short), f[2].to_s.to_i, bytes ? [] : fields, bytes, [])
        next @modelled << name if box
        if fat
          @structs[real_name] = @structs[SLICE]
          @fat << real_name
          @modelled << real_name
          next
        end
        # The checker's layout numbers a Rust struct's fields (f0, f1, ...); the program's names are in mrustc's HIR.
        real = lang == "rust" && names[short]
        next unless real && real.size == f.size - 4 && fields.all? { |x| x.name.match?(/\Af\d+\z/) }

        @structs[name].fields.each { |fl| fl.name = real[Integer(fl.name.delete_prefix("f"))] || fl.name }
      end
      return unless lang == "rust"

      @structs.values.uniq(&:object_id).each { |l| l.refs, l.fields = l.fields.partition { |x| pointer?(x.type) } }
    end

    def pointer?(node)
      h = PathbLean.head(node)
      return pointer?(node[1]) if h == "const" || h == "volatile"

      h == "ptr" || h == "byval"
    end

    def pointee(node)
      h = PathbLean.head(node)
      return pointee(node[1]) if h == "const" || h == "volatile"

      key(node[1])
    end

    # The key of a type node that is not a pointer.
    def key(node)
      PathbLean.refuse("a pointer value kept in memory") if pointer?(node)
      return node.key if node.is_a?(Keyed)

      h = PathbLean.head(node)
      return key(node[1]) if h == "const" || h == "volatile"

      if h == "array"
        count = Integer(node[1].to_s)
        PathbLean.refuse("an array of #{count} elements") unless count.between?(1, 256)
        elem = key(node[2])
        PathbLean.refuse("references in an array") unless ref_fields(elem).empty?
        return "A:#{count}:#{elem}"
      end

      if h == "struct"
        name = PathbLean.text(node[1])
        @structs[name] or PathbLean.refuse("the struct #{name}")
        PathbLean.refuse("the library type #{name}") if @lang == "rust" && !own_type?(name)
        use(layout_name(name))
        return "S:#{layout_name(name)}"
      end
      name = PathbProof::Types.parse_type(node, @data).to_s
      PathbLean.refuse("the type #{name}") unless name == "bool" || name == "void" || INTS[name]
      name
    end

    def use(name)
      return if @used.include?(name)

      @structs[name].fields.each do |f|
        PathbLean.refuse("a reference in a struct inside a struct") unless ref_fields(key(f.type)).empty?
      end
      @used << name
    end

    # The fields of a value of this type that hold references.
    def ref_fields(key)
      key.start_with?("S:") ? @structs[key[2..]].refs : []
    end

    def bytes?(key)
      key.start_with?("S:") && @structs[key[2..]].bytes
    end

    # The element type of a slice, or nil.
    def slice(key)
      key.start_with?("V:") ? key[2..] : nil
    end

    def element(key)
      slice(key) || array(key)[1]
    end

    # The array of `elem` that starts `offset` bytes into `whole`: `whole` itself, or a field of it at some depth.
    def array_field(whole, offset, elem)
      return whole if offset == 0 && array(whole)&.last == elem
      return nil unless whole.start_with?("S:")

      f = fields(whole).find { |x| offset >= x.offset && offset < x.offset + size(key(x.type)) }
      f && array_field(key(f.type), offset - f.offset, elem)
    end

    # [number of elements, element type] of an array type, or nil.
    def array(key)
      m = key.match(/\AA:(\d+):(.*)\z/) or return nil
      [m[1].to_i, m[2]]
    end

    # Whether a value of the type needs `default` to start from.
    def record?(key)
      key.start_with?("S:", "A:")
    end

    # The type of the array at `offset` of `whole` whose elements have size `stride`, or nil.
    def array_at(whole, offset, stride)
      return whole if offset == 0 && (array(whole) || slice(whole)) && size(element(whole)) == stride
      return nil if bytes?(whole)

      f = fields(whole).find { |x| offset >= x.offset && offset < x.offset + size(key(x.type)) }
      f && array_at(key(f.type), offset - f.offset, stride)
    end

    # mrustc's record of a tuple of two or more: a product in Lean.
    def tuple?(key)
      key.start_with?("S:ZRTT") && fields(key).size >= 2
    end

    def lean(key)
      if (elem = slice(key))
        elem = lean(elem)
        return "Array #{elem.include?(' ') && !elem.start_with?('(') ? "(#{elem})" : elem}"
      end
      return "Bool" if key == "bool"
      return "Unit" if key == "void"
      return "(#{fields(key).map { |f| lean(self.key(f.type)) }.join(' × ')})" if tuple?(key)
      return @structs[key[2..]].lean if key.start_with?("S:")

      if (a = array(key))
        elem = lean(a[1])
        elem = "(#{elem})" if elem.include?(" ") && !elem.start_with?("(")
        return "Vector #{elem} #{a[0]}"
      end

      INTS[key][0]
    end

    def size(key)
      return 1 << 62 if slice(key) # (not known, and no less than any part)
      return 1 if key == "bool"
      return @structs[key[2..]].size if key.start_with?("S:")
      return array(key)[0] * size(array(key)[1]) if array(key)

      INTS[key][1] / 8
    end

    # The fields of a struct, or the elements of an array, whose names are their indexes.
    def fields(key)
      return @structs[key[2..]].fields if key.start_with?("S:")

      count, elem = array(key)
      return [] unless count

      Array.new(count) { |k| Field.new(k, k * size(elem), Keyed.new(elem)) }
    end

    # `base.field`, of a value of type `whole`.
    def project(base, whole, field)
      return "#{base}[#{field.var}]!" if slice(whole)
      return "#{base}[#{field.is_a?(Dyn) ? field.var : field}]" if array(whole)
      return "#{base}.#{PathbLean.lean_name(field)}" unless tuple?(whole)

      i = fields(whole).index { |f| f.name == field }
      base + ".2" * i + (i == fields(whole).size - 1 ? "" : ".1")
    end

    # `base` with one field replaced.
    def updated(base, whole, field, value)
      return "#{base}.set! #{field.var} (#{value})" if slice(whole)
      if array(whole)
        at = field.is_a?(Dyn) ? "#{field.var}.val #{value.match?(/\A[\w.\[\]«»]+\z/) ? value : "(#{value})"} #{field.var}.isLt" : nil
        return "#{base}.set #{at || "#{field} (#{value})"}"
      end
      return "{ #{base} with #{PathbLean.lean_name(field)} := #{value} }" unless tuple?(whole)

      "(#{fields(whole).map { |f| f.name == field ? value : project(base, whole, f.name) }.join(', ')})"
    end

    # The field path of the part of `whole` at `offset` that has type `want`, or (want an Integer) that size.
    def path(whole, offset, want)
      return [] if offset == 0 && (want.is_a?(Integer) ? size(whole) == want : whole == want)

      PathbLean.refuse("a slice used without an index") if slice(whole)

      if bytes?(whole)
        PathbLean.refuse("a part of an enum that is not a number") if want.is_a?(Integer) || want.start_with?("S:", "A:")
        name = "b#{offset}_#{lean(want).downcase}"
        list = @structs[whole[2..]].fields
        unless list.any? { |x| x.name == name }
          # Two variants may keep different types in the same bytes; read as one, written as the other, they are not
          # two fields (a niche, such as the tag of an Option<bool> in the bool).
          if list.any? { |x| offset < x.offset + size(x.type.key) && x.offset < offset + size(want) }
            PathbLean.refuse("an enum whose variants keep different types in the same bytes")
          end
          list << Field.new(name, offset, Keyed.new(want))
        end
        return [name]
      end

      f = fields(whole).find { |x| offset >= x.offset && offset < x.offset + size(key(x.type)) }
      f or PathbLean.refuse("a part of #{lean(whole)} that is not a field of it")
      [f.name] + path(key(f.type), offset - f.offset, want)
    end

    def at(whole, path)
      path.reduce(whole) { |t, n| n.is_a?(Dyn) ? element(t) : key(fields(t).find { |f| f.name.to_s == n.to_s }.type) }
    end

    # Every scalar part under a type, as field paths.
    def leaves(key)
      return [[]] unless record?(key) && !bytes?(key)

      fields(key).flat_map { |f| leaves(self.key(f.type)).map { |p| [f.name] + p } }
    end

    def lean_names
      @structs.values.map(&:lean)
    end

    def declarations
      @used.reject { |n| tuple?("S:#{n}") }.map do |name|
        l = @structs[name]
        "structure #{l.lean} where\n" +
          l.fields.map { |f| "  #{PathbLean.lean_name(f.name)} : #{lean(key(f.type))}\n" }.join +
          "  deriving Repr, DecidableEq, Inhabited\n\n"
      end.join
    end
  end

  # A function of the IR. `params` are [register, name, type node, sret?].
  Func = Struct.new(:name, :lean, :ret, :params, :slots, :body, :obligations)

  def self.function(form, lean)
    fn = Func.new(text(form[1]), lean, nil, [], {}, [], [])
    form[2..].each do |item|
      case head(item)
      when "ret" then fn.ret = item[1]
      when "params"
        item[1..].each do |p|
          case head(p)
          when "param" then fn.params << [p[1].to_s, text(p[2]), p[3], false]
          when "sret" then fn.params << [p[1].to_s, "result", p[2], true]
          else fn.params << [nil, nil, nil, false]
          end
        end
      when "slot" then fn.slots[text(item[1])] = item[2]
      when "noexcept", "eh-noexcept", "static", "weak", "annotate", "param-nonnull" then nil
      when "drop-obligation" then fn.obligations << item
      else fn.body << item
      end
    end
    fn
  end

  # A block of the graph. Before the pointers are resolved the statements are the IR's; after, they are
  #   [:decl, var, type]
  #   [:let, var, pre-lines, expr, uses, needs, gives]   var := expr. `uses` are the variables of the Lean text, `needs`
  #                                                      the parts that must have a value, `gives` the parts that get one
  #   [:call, pattern, fn, args, uses, needs, gives]     let pattern ← fn args
  #   term: [:goto, id] [:if, cond, yes, no] [:return, [expr or nil], uses, needs] [:fail, what]
  Block = Struct.new(:stmts, :term)

  # A translated function, as its callers see it. `params` are [:val, type] or [:ref, type]; `written` the reference
  # parameters it changes, whose last values it returns; `ref` the type pointed to when it returns a reference (then
  # the result is the value and a backward function giving back every reference parameter).
  Done = Struct.new(:lean, :params, :written, :ret, :ref, :sret)

  # A borrow a returned reference holds: the variable with its value, the backward function, and what it was taken
  # from. Only one that has been written through (`dirty`) has anything left to give back.
  Loan = Struct.new(:root, :back, :targets, :dirty)

  # What is known about pointers at a point of a path: pointer registers and variables => [root, offset] or nil.
  # `zero` is the bytes of each variable known to be zero since a zero-fill of an enum, within one block.
  State = Struct.new(:env, :loans, :dead, :zero) do
    def copy
      State.new(env.dup, loans.map { |l| Loan.new(l.root, l.back, l.targets, l.dirty) }, dead.dup, zero.transform_values(&:dup))
    end

    def signature
      [env.sort_by(&:first), loans.map(&:to_a), dead.to_a.sort]
    end
  end

  class Translator
    def initialize(fn, done, types, lang, namespace)
      @namespace = namespace
      @fn = fn
      @done = done
      @types = types
      @lang = lang
      @lean = fn.lean
      @type = {}        # variable => type key, or "F:<Lean type>" for a backward function
      @blocks = []
      @labels = {}
      @pointee = {}
      @fresh = 0
    end

    def head(node)
      PathbLean.head(node)
    end

    def var(name)
      PathbLean.lean_name(name)
    end

    def register(reg)
      "t__#{reg.to_s[1..]}"
    end

    def lean_type(key)
      key.start_with?("F:") ? key[2..] : @types.lean(key)
    end

    # --- the control flow of the IR, as a graph ------------------------------------------------------------------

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

    def flatten
      @blocks = []
      @labels = {}
      @cur = new_block
      stmts(@fn.body, nil, nil)
      terminate(@void ? [:return, nil] : [:fail, "undefined"])
    end

    def stmts(list, brk, cont)
      list.each { |s| stmt(s, brk, cont) }
    end

    def stmt(s, brk, cont)
      case head(s)
      when "loc", "nonnull", "assign-whole", "infer-intact", "result-sources", "readonly", "drop-live", "drop-state", "drop-state-if-live",
           "drop-vacant", "drop-maybe",
           # (an index is checked where it is used, against the array it indexes)
           "bounds" then nil
      when "block" then stmts(s[1..], brk, cont)
      when "if" then branch(s, brk, cont)
      when "loop" then loop_stmt(s)
      when "switch" then switch(s, cont)
      when "break"
        terminate([:goto, brk || PathbLean.refuse("a break outside a loop")])
        continue_at(new_block)
      when "continue"
        terminate([:goto, cont || PathbLean.refuse("a continue outside a loop")])
        continue_at(new_block)
      when "goto"
        terminate([:goto, label_block(PathbLean.text(s[1]))])
        continue_at(new_block)
      when "label"
        id = label_block(PathbLean.text(s[1]))
        terminate([:goto, id])
        continue_at(id)
      when "return"
        terminate([:return, s[1]])
        continue_at(new_block)
      when "unreachable", "trap"
        terminate([:fail, "undefined"])
        continue_at(new_block)
      when "through-mut" then nil
      when "decl", "scope-end", "store", "let", "set", "eval", "copy", "move", "zero-fill"
        emit(s)
      else
        PathbLean.refuse("the statement #{head(s) || s}")
      end
    end

    def branch(s, brk, cont)
      arms = s[2..].to_h { |a| [a[0].to_s, a[1..]] }
      yes = new_block
      no = new_block
      join = new_block
      terminate([:if, s[1], yes, no])
      { yes => arms["then"] || [], no => arms["else"] || [] }.each do |id, body|
        continue_at(id)
        stmts(body, brk, cont)
        terminate([:goto, join])
      end
      continue_at(join)
    end

    def loop_stmt(s)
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
      body = s[2][1..]
      body = body[0][1..] while body.size == 1 && head(body[0]) == "block"
      exit = new_block
      marks = body.each_index.filter_map { |i| [i, new_block] if %w[case default].include?(head(body[i])) }.to_h
      marks.each do |i, id|
        next unless head(body[i]) == "case"

        PathbLean.refuse("a case range") if body[i].size > 2
        nxt = new_block
        @fresh += 1
        flag = "sw__#{@fresh}"
        emit([:casecmp, flag, s[1], body[i][1]])
        terminate([:if, flag, id, nxt])
        continue_at(nxt)
      end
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

    def successors(term)
      case term[0]
      when :goto then [term[1]]
      when :if then [term[2], term[3]]
      else []
      end
    end

    # --- which pointers matter where -----------------------------------------------------------------------------

    def pointer_slot?(name)
      (ty = @fn.slots[name]) && @types.pointer?(ty)
    end

    # The names under which the references a variable holds are followed.
    def field_slots(name)
      return [] unless (node = @fn.slots[name]) && !@types.pointer?(node) && PathbLean.head(node) == "struct"

      @types.ref_fields("S:#{@types.layout_name(PathbLean.text(node[1]))}").map { |f| "$#{name}@#{f.offset}" }
    rescue KeyError, NoMethodError
      []
    end

    def pointer_keys(node, out)
      case node
      when Array then node.each { |n| pointer_keys(n, out) }
      when Sym
        return out unless node.sigil == "$"

        out << "$#{node.name}" if pointer_slot?(node.name)
        out.concat(field_slots(node.name))
      when String then out << node.to_s if @pointer_regs.include?(node.to_s)
      end
      out
    end

    def pointer_def(st)
      case head(st)
      when "let" then @types.pointer?(st[2]) ? st[1].to_s : nil
      when "set" then @pointer_regs.include?(st[1].to_s) ? st[1].to_s : nil
      when "store" then st[2].is_a?(Sym) && st[2].sigil == "$" && pointer_slot?(st[2].name) ? "$#{st[2].name}" : nil
      end
    end

    def find_live_pointers
      @pointer_regs = Set.new(@fn.params.select { |p| p[2] && (p[3] || @types.pointer?(p[2])) }.map(&:first))
      find = lambda do |node|
        next unless node.is_a?(Array)

        @pointer_regs << node[1].to_s if head(node) == "let" && @types.pointer?(node[2])
        node.each { |n| find.(n) }
      end
      find.(@fn.body)
      use = {}
      defs = {}
      succ = @blocks.each_index.to_h { |i| [i, successors(@blocks[i].term)] }
      @blocks.each_with_index do |b, i|
        u = Set.new
        d = Set.new
        b.stmts.each do |st|
          next unless st[0].is_a?(PathbProof::Atom) || st[0].is_a?(String)

          dst = pointer_def(st)
          read = pointer_keys(dst ? st[3..] : st, [])
          read.concat(pointer_keys(st[1], [])) if head(st) == "store" && !dst
          read.each { |k| u << k unless d.include?(k) }
          d << dst if dst
        end
        pointer_keys(b.term.drop(1), []).each { |k| u << k unless d.include?(k) } if %i[if return].include?(b.term[0])
        use[i] = u
        defs[i] = d
      end
      @live_pointers = LeanCfg.liveness(@blocks.each_index.to_a, succ, use, defs)
    end

    # --- resolving the pointers --------------------------------------------------------------------------------

    # Each block is written out once for each state it is entered in.
    def specialise
      @out = []
      made = {}
      work = []
      request = lambda do |raw, state|
        kept = state.copy
        kept.zero.clear
        live = @live_pointers[raw]
        # A live pointer to a pointer variable keeps that variable.
        live = live.to_set
        loop do
          more = kept.env.flat_map do |k, v|
            next [] unless live.include?(k) && v

            v[0] == :slot ? ["$#{v[1]}"] : kept.env.keys.select { |f| f.start_with?("$#{v[0]}@") }
          end.reject { |k| live.include?(k) }
          break if more.empty?

          live.merge(more)
        end
        kept.env.select! { |k, _| live.include?(k) }
        roots = kept.env.values.compact.map(&:first)
        kept.dead.select! { |r| roots.include?(r) }
        made[[raw, kept.signature]] ||= begin
          PathbLean.refuse("too many paths to write out") if @out.size >= 200
          @out << nil
          work << [raw, kept, @out.size - 1]
          @out.size - 1
        end
      end
      request.(0, @entry_state)
      until work.empty?
        raw, state, id = work.shift
        @state = state
        @code = []
        # What a constructor or a function returning a struct writes into.
        declare_result if raw == 0 && @sret
        @code.concat(@prelude) if raw == 0
        @blocks[raw].stmts.each { |st| step(st) }
        term = term(@blocks[raw].term, request)
        @out[id] = Block.new(@code, term)
      end
      @blocks = @out
    end

    def declare_result
      @code << [:decl, "ret__", @ret] if @types.record?(@ret)
    end

    def term(t, request)
      case t[0]
      when :goto then [:goto, request.(t[1], @state)]
      when :if
        cond = if t[1].is_a?(String) && t[1].start_with?("sw__")
                 [t[1], "bool", [t[1]]]
               else
                 operand(t[1])
               end
        PathbLean.refuse("a condition of type #{cond[1]}") unless cond[1] == "bool"
        [:if, cond[0], request.(t[2], @state.copy), request.(t[3], @state.copy), cond[2]]
      when :return then return_term(t[1])
      else t
      end
    end

    def return_term(node)
      if @ref_result
        place = node && pointer(node) or PathbLean.refuse("a returned reference that is null")
        root, = place
        unless @ref_roots.include?(root) || @state.loans.any? { |l| l.root == root }
          PathbLean.refuse("a returned reference to a local")
        end
        value, uses, needs = read(place, @ref_result)
        back = backward(place)
        return [:return, [value, back[0]], uses + back[1], needs + back[2]]
      end
      give_all_back
      if @sret
        value, uses, needs = read(["ret__", 0], @ret)
      elsif @void
        value, uses, needs = nil, [], []
      else
        node or PathbLean.refuse("a return without a value")
        value, type, uses = operand(node)
        PathbLean.refuse("a result of type #{type}") unless type == @ret
        needs = uses
      end
      [:return, [value], uses, needs]
    end

    # `fun given => ...`: what the reference parameters are once the returned reference has its last value.
    def backward(place)
      saved = [@state, @code]
      @state = @state.copy
      @code = []
      @type["given__"] = @ref_result
      write(place, @ref_result, "given__", [])
      give_all_back
      lines = @code.flat_map { |st| emit_stmt(st) }
      bound = Set["given__"]
      uses = Set.new
      needs = Set.new
      @code.each do |st|
        uses.merge(reads(st).reject { |v| bound.include?(v) })
        needs.merge(st[5].reject { |v| bound.include?(v.split(".").first) })
        bound.merge(writes(st))
      end
      roots = @ref_roots.map { |r| var(r) }
      uses.merge(roots.reject { |v| bound.include?(v) })
      needs.merge(roots.reject { |v| bound.include?(v) })
      @state, @code = saved
      ["(#{(['fun given__ =>'] + lines.map { |l| "#{l};" } + [tuple(roots)]).join(' ')})", uses.to_a, needs.to_a]
    end

    def tuple(vals)
      vals.empty? ? "()" : vals.size == 1 ? vals[0] : "(#{vals.join(', ')})"
    end

    # --- places ------------------------------------------------------------------------------------------------

    # The place [root, offset] a pointer expression names, or nil for null.
    def pointer(node)
      case head(node)
      when "offset"
        base = pointer(node[1]) or PathbLean.refuse("arithmetic on a null pointer")
        PathbLean.refuse("a part of a pointer variable") if base[0] == :slot
        [base[0], base[1] + Integer(node[2].to_s), *base[2..]]
      when "index" then element(node)
      when "null" then nil
      # The same bytes seen as another type: what is read there is checked where it is read.
      when "bitcast" then pointer(node[2])
      when nil
        if node.is_a?(Sym)
          PathbLean.refuse("the address #{node}") unless node.sigil == "$"
          return [:slot, node.name] if pointer_slot?(node.name)

          name = node.name
          @type[var(name)] ||= @types.key(@fn.slots.fetch(name) { PathbLean.refuse("the address #{node}") })
          [name, 0]
        else
          @state.env.fetch(node.to_s) { PathbLean.refuse("a pointer that is not followed (#{node})") }
        end
      else
        PathbLean.refuse("a pointer value (#{head(node)})")
      end
    end

    # &base[index]: a constant index in bounds is an offset; another is checked here, and the place is
    # [root, offset, [offset of the array, the checked index, size of an element, type of the array]].
    def element(node)
      base = pointer(node[1]) or PathbLean.refuse("an index into a null pointer")
      root, offset, dyn = base
      PathbLean.refuse("two indexes not known before the program runs") if dyn || root == :slot
      stride = Integer(node[3].to_s)
      whole = @type[var(root)] or PathbLean.refuse("a pointer to #{root}, which has no type here")
      array = @types.array_at(whole, offset, stride) or PathbLean.refuse("an index that is not into an array")
      count = @types.slice(array) ? nil : @types.array(array)[0]
      if count && head(node[2]) == "const"
        n = Integer(node[2][2].to_s, 0)
        return [root, offset + n * stride] if n >= 0 && n < count
      end
      i, type, uses = operand(node[2])
      PathbLean.refuse("an index of type #{type}") unless INTS[type]
      at = INTS[type][2] ? "#{paren(i)}.toInt" : "(#{paren(i)}.toNat : Int)"
      name = "ix__#{node[2].to_s.delete_prefix('%').gsub(/\W/, '')}"
      # A pointer kept from before would move with the new index.
      held = @state.env.values.compact + @state.loans.flat_map { |l| l.targets.map { |_, (place, _)| place } }
      PathbLean.refuse("a reference to an element kept while the index changes") if held.any? { |h| h[2] && h[2][1] == name }
      if count
        @type[name] = "F:Fin #{count}"
        fail_with = @lang == "rust" ? ".explicit" : ".undefined"
        @code << [:call, name, "Rust.index #{fail_with} #{count} #{at}", [], uses, uses, [name]]
      else
        @type[name] = "F:Nat"
        read = uses + [var(root)]
        @code << [:call, name, "Rust.sliceIndex #{var(root)}.size #{at}", [], read, read, [name]]
      end
      [root, offset, [offset, name, stride, array]]
    end

    # [from, to) of the bytes a place of this type may be.
    def extent(place, type)
      return [place[1], place[1] + @types.size(type)] unless place[2]

      base, _, _, array = place[2]
      [base, base + @types.size(array)]
    end

    def text_of(root, path)
      type = @type.fetch(var(root))
      path.each_with_index.reduce(var(root)) do |text, (field, k)|
        @types.project(text, @types.at(type, path[0, k]), field)
      end
    end

    # The name of a part for the check of initialization: up to the first index not known, the whole array.
    def part(root, path)
      ([var(root)] + path.take_while { |f| !f.is_a?(Types::Dyn) }).join(".")
    end

    def locate(place, want)
      root, offset, dyn = place
      PathbLean.refuse("the address of a reference used as a value") if root == :slot
      PathbLean.refuse("a reference used after what it borrows was used again") if @state.dead.include?(root)
      whole = @type[var(root)] or PathbLean.refuse("a pointer to #{root}, which has no type here")
      return [root, @types.path(whole, offset, want)] unless dyn

      base, name, stride, array = dyn
      PathbLean.refuse("a pointer moved out of its element") unless offset >= base && offset < base + stride
      inside = @types.path(@types.element(array), offset - base, want)
      [root, @types.path(whole, base, array) + [Types::Dyn.new(name)] + inside]
    end

    # The variables an indexed place reads besides its object.
    def index_of(place)
      place[2] ? [place[2][1]] : []
    end

    # [Lean expression, variables used, parts needed] of the value at a place.
    def read(place, type)
      root, path = locate(place, type)
      access(root, false)
      [text_of(root, path), [var(root)] + index_of(place), [part(root, path)] + index_of(place)]
    end

    def write(place, type, expr, uses, needs = uses)
      root, path = locate(place, type)
      access(root, true)
      place[2] ? @state.zero.delete(root) : written(root, place[1], @types.size(type))
      return let(var(root), expr, uses, needs) if path.empty?

      value = expr
      (path.size - 1).downto(0) do |k|
        value = @types.updated(text_of(root, path[0...k]), @types.at(@type.fetch(var(root)), path[0...k]), path[k], value)
      end
      # A write to an element not known gives no part a value, and needs the whole array to have one.
      more = index_of(place)
      gives = [part(root, path)]
      if place[2]
        needs += gives
        gives = []
      end
      @code << [:let, var(root), [], value, uses + [var(root)] + more, needs + more, gives]
    end

    def let(dst, expr, uses, needs = uses, pre = [])
      @code << [:let, dst, pre, expr, uses, needs, [dst]]
    end

    # Something reads or writes `root`: a borrow of it gives back what was written through it, and ends if the
    # object changes under it.
    def access(root, writing)
      # A use through a borrow is a use of what it borrows: other borrows of that give back first (C++ allows two).
      @state.loans.select { |l| l.root == root }.each do |own|
        roots = own.targets.map { |r, _| r }
        @state.loans.reverse.each do |l|
          next if l.equal?(own) || !@state.loans.include?(l) || l.targets.none? { |r, _| roots.include?(r) }

          give_back(l) if writing || l.dirty
        end
      end
      PathbLean.refuse("a reference used after what it borrows was used again") if @state.dead.include?(root)
      @state.loans.reverse.each do |l|
        next unless @state.loans.include?(l) && l.targets.any? { |r, _| r == root }

        give_back(l) if writing || l.dirty
      end
      @state.loans.each { |l| l.dirty = true if writing && l.root == root }
    end

    def give_back(loan)
      @state.loans.reverse.each { |l| give_back(l) if l.targets.any? { |r, _| r == loan.root } && @state.loans.include?(l) }
      return unless @state.loans.delete(loan)

      @state.dead << loan.root
      return unless loan.dirty

      PathbLean.refuse("a write through a reference that may be to either of two overlapping objects") if overlap?(loan.targets)
      apply(loan)
    end

    def apply(loan, which = loan.targets.each_index.to_a)
      names = loan.targets.each_index.map { |k| which.include?(k) ? "gave__#{@fresh += 1}" : "_" }
      value = var(loan.root)
      @code << [:let, tuple(names), [], "#{loan.back} #{value}", [loan.back, value], [value], names - ["_"]]
      which.each do |k|
        place, type = loan.targets[k][1]
        write(place, type, names[k], [names[k]])
      end
    end

    def overlap?(targets)
      targets.combination(2).any? do |(r, (p, t)), (r2, (q, u))|
        a = extent(p, t)
        b = extent(q, u)
        r == r2 && a[0] < b[1] && b[0] < a[1]
      end
    end

    # The places a target may be: those a borrow was taken from, for a place in a borrowed value.
    def objects(target)
      loan = @state.loans.find { |l| l.root == target[0] }
      loan ? loan.targets.flat_map { |t| objects(t) } : [target]
    end

    def give_all_back
      give_back(@state.loans.last) until @state.loans.empty?
    end

    # --- the statements --------------------------------------------------------------------------------------------

    def step(st)
      return case_compare(st) if st[0] == :casecmp

      case head(st)
      when "decl" then declare(st)
      when "scope-end"
        name = st[1].is_a?(Sym) ? st[1].name : nil
        return unless name

        forget_refs(name)
        if pointer_slot?(name)
          @state.env.delete("$#{name}")
        elsif @type[var(name)]
          access(name, true)
        end
      when "store" then store(st)
      when "let" then assign(st[1].to_s, st[2], st[3])
      when "set"
        reg = st[1].to_s
        if @pointer_regs.include?(reg)
          @state.env[reg] = pointer(st[2])
        else
          value(register(reg), @type[register(reg)], st[2])
        end
      when "copy", "move" then copy(st)
      when "zero-fill" then zero_fill(Integer(st[1].to_s), st[2])
      when "eval"
        case head(st[1])
        when "call" then call(nil, st[1])
        when "move-value" then nil
        else PathbLean.refuse("the statement (eval #{head(st[1])})")
        end
      end
    end

    def case_compare(st)
      _, flag, val, const = st
      v, type, uses = operand(val)
      PathbLean.refuse("a switch on #{type}") unless INTS[type]
      c, = operand(const)
      @type[flag] = "bool"
      let(flag, "(#{v} == #{c})", uses)
    end

    # A declaration starts a variable with no value. Lean needs one to put the fields of a struct in, so a struct
    # starts as `default`, which no read may reach (check_initialized).
    def declare(st)
      return unless st[1].is_a?(Sym) && st[1].sigil == "$"

      name = st[1].name
      return @state.env.delete("$#{name}") if pointer_slot?(name)

      forget_refs(name) unless @param_names.include?(name)
      return if @param_names.include?(name)

      type = @type[var(name)] ||= @types.key(@fn.slots.fetch(name))
      @state.loans.delete_if { |l| l.root == name }
      @state.dead.delete(name)
      @code << [:decl, var(name), type]
    end

    def forget_refs(name)
      @state.env.delete_if { |k, _| k.start_with?("$#{name}@") }
    end

    # The name of the reference field at a place, or nil where there is none.
    def ref_field(place)
      return nil unless place && place[0] != :slot && !place[2]

      root, offset = place
      type = @type[var(root)] or return nil
      "$#{root}@#{offset}" if @types.ref_fields(type).any? { |f| f.offset == offset }
    end

    def store(st)
      ty, addr, val = st[1], st[2], st[3]
      if addr.is_a?(Sym) && addr.sigil == "$" && pointer_slot?(addr.name)
        @state.env["$#{addr.name}"] = pointer(val)
        return
      end
      if !addr.is_a?(Sym) && (to = pointer(addr)) && to[0] == :slot
        @state.env["$#{to[1]}"] = pointer(val)
        return
      end
      if @types.pointer?(ty)
        field = ref_field(pointer(addr)) or PathbLean.refuse("a reference kept in memory")
        # In a struct the caller sees, the new reference would have to be given back.
        PathbLean.refuse("a reference stored into a parameter") if @seen_by_caller.include?(field[1..].split("@").first)
        @state.env[field] = pointer(val)
        return
      end
      type = @types.key(ty)
      place = pointer(addr) or PathbLean.refuse("a store through a null pointer")
      # A parameter stored into its own variable.
      return if @param_regs[val.to_s] == place[0] && place[1] == 0

      e, from, uses = operand(val)
      PathbLean.refuse("a store of #{from} as #{type}") unless from == type
      write(place, type, e, uses)
    end

    def copy(st)
      # `(move N place)` only says that the place was moved from.
      return if head(st) == "move" && st.size == 3

      size = Integer(st[1].to_s)
      dst = pointer(st[2]) or PathbLean.refuse("a copy to a null pointer")
      src = pointer(st[3]) or PathbLean.refuse("a copy from a null pointer")
      return if dst == src

      root, path = locate(src, size)
      type = @types.at(@type[var(root)], path)
      e, uses, needs = read(src, type)
      write(dst, type, e, uses, needs)
      copy_refs(type, src, dst)
    end

    def copy_refs(type, src, dst)
      return if @types.ref_fields(type).empty?

      PathbLean.refuse("a reference copied into a parameter") if @seen_by_caller.include?(dst[0])
      PathbLean.refuse("references in an element of an array") if src[2] || dst[2]
      @types.ref_fields(type).each do |f|
        from = "$#{src[0]}@#{src[1] + f.offset}"
        to = "$#{dst[0]}@#{dst[1] + f.offset}"
        @state.env.key?(from) ? @state.env[to] = @state.env[from] : @state.env.delete(to)
      end
    end

    # An enum's constructor zero-fills it, writes its parts and zero-fills the padding between them: the first is the
    # record's default, and the later ones are of bytes that are zero still.
    def zero_fill(size, addr)
      place = pointer(addr) or PathbLean.refuse("a zero-fill through a null pointer")
      root, offset = place
      return if (@state.zero[root] || []).any? { |from, to| from <= offset && offset + size <= to }

      count, elem = @types.array(@type[var(root)] || "")
      if count && !place[2] && size != @types.size(@type[var(root)])
        width = @types.size(elem)
        PathbLean.refuse("the statement zero-fill") unless (offset % width).zero? && (size % width).zero?
        (size / width).times { |k| write([root, offset + k * width], elem, "(default : #{lean_type(elem)})", []) }
        return
      end
      _, path = locate(place, size)
      type = @types.at(@type[var(root)], path)
      PathbLean.refuse("the statement zero-fill") unless @types.bytes?(type) || @types.array(type)
      write(place, type, "(default : #{lean_type(type)})", [])
      (@state.zero[root] ||= []) << [offset, offset + size]
    end

    # The bytes [offset, offset + size) of `root` are written: they are not known to be zero now.
    def written(root, offset, size)
      return unless @state.zero[root]

      @state.zero[root] = @state.zero[root].flat_map do |from, to|
        next [[from, to]] if offset + size <= from || to <= offset

        [[from, offset], [offset + size, to]].reject { |a, b| a >= b }
      end
    end

    # (let %r T expr)
    def assign(reg, ty, expr)
      if @types.pointer?(ty)
        pointee = ty
        pointee = pointee[1] while %w[const volatile].include?(head(pointee))
        @pointee[reg] = pointee[1] if head(pointee) == "ptr"
        @state.env[reg] =
          case head(expr)
          when "load"
            from = pointer(expr[2])
            if from && from[0] == :slot
              @state.env.fetch("$#{from[1]}") { PathbLean.refuse("the pointer #{from[1]} before it is set") }
            else
              field = ref_field(from) or PathbLean.refuse("a pointer kept in memory")
              @state.env.fetch(field) { PathbLean.refuse("a reference in a struct before it is set") }
            end
          when "borrow" then pointer(expr[4])
          when "reborrow" then pointer(expr[5])
          when "call" then return call(reg, expr, ty)
          else pointer(expr)
          end
        return
      end
      dst = register(reg)
      @type[dst] = @types.key(ty)
      value(dst, @type[dst], expr)
    end

    # An operand: [Lean expression, type, variables read].
    def operand(node)
      case head(node)
      when "const"
        ty = @types.key(node[1])
        return [node[2].to_s == "0" || node[2].to_s == "false" ? "false" : "true", ty, []] if ty == "bool"

        n = Integer(node[2].to_s, 0)
        _, bits, signed = INTS[ty] || PathbLean.refuse("a constant of #{ty}")
        n &= (1 << bits) - 1
        n -= 1 << bits if signed && n >= (1 << (bits - 1))
        ["(#{n} : #{lean_type(ty)})", ty, []]
      when "byval"
        type = @types.key(node[1])
        e, uses, = read(pointer(node[2]) || PathbLean.refuse("a null pointer"), type)
        [e, type, uses]
      when nil
        s = node.to_s
        PathbLean.refuse("the operand #{s}") unless s.start_with?("%")
        PathbLean.refuse("a pointer used as a value") if @pointer_regs.include?(s)
        name = @param_regs[s] ? var(@param_regs[s]) : register(s)
        ty = @type[name] or PathbLean.refuse("the register #{s} before it is set")
        [name, ty, [name]]
      else
        PathbLean.refuse("the operand (#{head(node)} ...)")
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
        let(dst, e, uses)
      when "load"
        type = @types.key(expr[1])
        e, uses, needs = read(pointer(expr[2]) || PathbLean.refuse("a load through a null pointer"), type)
        let(dst, e, uses, needs)
      when "call" then call(dst, expr)
      when "iconv" then let(dst, *convert(ty, operand(expr[2])))
      when "not", "cneg", "wneg" then unary(dst, ty, op, expr)
      else binary(dst, ty, op, expr)
      end
    end

    def unary(dst, ty, op, expr)
      e, _, uses = operand(expr[2])
      case op
      when "cneg" then INTS.dig(ty, 1).to_i >= 32 ? checked(dst, "Cxx.neg #{paren(e)}", uses) : let(dst, "-#{paren(e)}", uses)
      when "wneg" then let(dst, "-#{paren(e)}", uses)
      else let(dst, ty == "bool" ? "!#{paren(e)}" : "~~~#{paren(e)}", uses)
      end
    end

    # `let dst ← call`
    def checked(dst, call, uses)
      @code << [:call, dst, call, [], uses, uses, [dst]]
    end

    def binary(dst, ty, op, expr)
      opty = @types.key(expr[1])
      a, at, au = operand(expr[2])
      b, bt, bu = operand(expr[3])
      uses = au + bu
      base, sign = op.split(".")
      if COMPARE[base]
        PathbLean.refuse("a comparison of #{at} and #{bt}") unless at == bt
        PathbLean.refuse("the comparison #{op}") if sign && sign != (INTS.dig(opty, 2) ? "s" : "u")
        rel = COMPARE[base]
        return let(dst, %w[== !=].include?(rel) ? "(#{a} #{rel} #{b})" : "decide (#{a} #{rel} #{b})", uses)
      end
      a = paren(a)
      b = paren(b)
      if WRAPPING[op]
        lean = ty == "bool" ? { "and" => "&&", "or" => "||", "xor" => "!=" }.fetch(op) { PathbLean.refuse("#{op} on bool") } : WRAPPING[op]
        return let(dst, "#{a} #{lean} #{b}", uses)
      end
      if CHECKED[op]
        name, sign = CHECKED[op]
        return let(dst, "#{a} #{sign} #{b}", uses) if INTS.dig(ty, 1).to_i < 32

        return checked(dst, "Cxx.#{name} #{a} #{b}", uses)
      end

      lean, bits, signed = INTS[ty] || PathbLean.refuse("#{op} on #{ty}")
      case base
      when "cdiv", "crem", "sdiv", "srem", "udiv", "urem", "div", "rem"
        fn = base.end_with?("div") ? "div" : "rem"
        checked(dst, signed ? "Rust.s#{fn} #{lean}.minValue #{a} #{b}" : "Rust.u#{fn} #{a} #{b}", uses)
      when "cshl", "cshr", "shl", "shr"
        _, _, asigned = INTS[bt] || PathbLean.refuse("a shift by #{bt}")
        amount = asigned ? "#{b}.toInt" : "(#{b}.toNat : Int)"
        @fresh += 1
        sh = "sh__#{@fresh}"
        sym = base.end_with?("shl") ? "<<<" : ">>>"
        of = signed ? "#{lean}.ofInt #{sh}" : "#{lean}.ofNat #{sh}"
        let(dst, "#{a} #{sym} (#{of})", uses, uses, ["let #{sh} ← Cxx.shiftBy #{bits} #{amount}"])
      else
        PathbLean.refuse("the operation #{op}")
      end
    end

    # A conversion between integers is the value modulo the width of the target.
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

    # --- calls ---------------------------------------------------------------------------------------------------

    # A function of Rust's core that the program calls, or nil.
    def core_call(name)
      return nil unless @lang == "rust"

      if (m = name.match(/\d+(wrapping|saturating)_(add|sub|mul)0g\z/))
        [m[1], m[2]]
      elsif (m = name.match(/\AZRQ.*3ops5arith\d+(Add|Sub|Mul|Div|Rem)\d/)) && !name.include?("3cD3bin")
        # `&a * &b` and its kin, for the integers.
        ["ops", m[1].downcase]
      elsif name.match?(/panic/)
        ["panic"]
      end
    end

    SLICE_LEN = /\AZRIS.*3len0g\z/

    # `s.len()`: the second word of the slice reference.
    def slice_len(dst, args)
      arg = args[0]
      unless args.size == 1 && head(arg) == "byval" && @types.struct_of(arg[1]).to_s.match?(Types::FAT)
        PathbLean.refuse("a length of something that is not a slice")
      end
      place = pointer(arg[2]) or PathbLean.refuse("a null slice")
      e, uses, needs = read([place[0], place[1] + 8], "u64")
      let(dst, e, uses, needs)
    end

    BOX_NEW = /\AZRIG\dcF10alloc0_0_05boxed3Box.*3new0g\z/

    # A slice argument, its pointer and its length: [place, Lean value, variables, parts needed, the count of the array
    # it was made from or nil]. The length has to be the object's.
    def slice_arg(ptr, length, type)
      place = pointer(ptr) or PathbLean.refuse("a null slice")
      root, offset, dyn = place
      len, len_type, len_uses = operand(length)
      PathbLean.refuse("a slice length of type #{len_type}") unless len_type == "u64"
      whole = @type[var(root)] or PathbLean.refuse("a pointer to #{root}, which has no type here")
      PathbLean.refuse("a slice of a part of an indexed element") if dyn
      if @types.slice(whole) == @types.slice(type) && offset == 0
        count = nil
        of = type
        size = "#{var(root)}.size"
      else
        of = @types.array_field(whole, offset, @types.slice(type))
        PathbLean.refuse("a slice of something that is not an array") unless of
        count = @types.array(of)[0]
        size = count.to_s
      end
      e, uses, needs = read(place, of)
      @code << [:call, "_", "Rust.sameLen #{size} #{paren(len)}.toNat", [], uses + len_uses, needs + len_uses, []]
      [place, count ? "#{paren(e)}.toArray" : e, uses + len_uses, needs + len_uses, count]
    end

    # `Box::new(x)`: the box is its value.
    def box_new(args)
      PathbLean.refuse("a Box made in an unknown way") unless args.size == 2 && head(args[0]) == "sret"
      place = pointer(args[0][2]) or PathbLean.refuse("a Box without a place")
      e, type, uses = operand(args[1])
      write(place, type, e, uses)
    end

    # [expression, type, variables, parts needed] of an argument that is a number or a reference to one.
    def by_value(node)
      key = node.to_s
      if node.is_a?(Sym) || @pointer_regs.include?(key) || head(node) == "offset"
        place = pointer(node) or PathbLean.refuse("a null reference")
        root, offset = place
        PathbLean.refuse("a reference to a reference") if root == :slot
        type = @types.key(@pointee.fetch(key) { PathbLean.refuse("a reference of no known type") })
        e, uses, needs = read(place, type)
        return [e, type, uses, needs]
      end
      e, t, uses = operand(node)
      [e, t, uses, uses]
    end

    def call(dst, expr, ptr_type = nil)
      sym = expr[2]
      PathbLean.refuse("an indirect call") unless sym.is_a?(Sym) && sym.sigil == "&"
      args = expr[3..]
      if (core = core_call(sym.name))
        return @code << [:call, "_", "(Rust.fail .explicit : Rust.Result Unit)", [], [], [], []] if core[0] == "panic"

        if core[0] == "ops"
          (a, t, au, an), (b, u, bu, bn) = args.map { |x| by_value(x) }
          PathbLean.refuse("arithmetic on #{t} and #{u}") unless t == u && INTS[t] && @type[dst] == t
          if %w[div rem].include?(core[1])
            fn = INTS[t][2] ? "Rust.s#{core[1]} #{INTS[t][0]}.minValue" : "Rust.u#{core[1]}"
            return @code << [:call, dst, "#{fn} #{paren(a)} #{paren(b)}", [], au + bu, an + bn, [dst]]
          end
          sign = { "add" => "+", "sub" => "-", "mul" => "*" }.fetch(core[1])
          return let(dst, "#{paren(a)} #{sign} #{paren(b)}", au + bu, an + bn)
        end
        (a, t, au), (b, _, bu) = args.map { |x| operand(x) }
        sign = { "add" => "+", "sub" => "-", "mul" => "*" }.fetch(core[1])
        return let(dst, "#{paren(a)} #{sign} #{paren(b)}", au + bu) if core[0] == "wrapping"

        PathbLean.refuse("a signed saturating operation") if INTS.dig(t, 2) || core[1] == "mul"
        top = core[1] == "add" ? " (-1 : #{lean_type(t)})" : ""
        return let(dst, "Rust.sat#{core[1].capitalize}#{top} #{paren(a)} #{paren(b)}", au + bu)
      end
      return box_new(args) if @lang == "rust" && sym.name.match?(BOX_NEW)
      return slice_len(dst, args) if @lang == "rust" && sym.name.match?(SLICE_LEN)

      callee = @done[sym.name] or PathbLean.refuse("a call of #{PathbLean.rust_name(sym.name) || PathbProof::IRParse.demangle(sym.name)}")

      result_place = nil
      if callee.sret
        first = args.first
        if callee.sret == :constructor
          result_place = pointer(first)
        else
          PathbLean.refuse("a call without a place for its result") unless head(first) == "sret"
          result_place = pointer(first[2])
        end
        args = args.drop(1)
      end
      taken = callee.params.sum { |kind, _| kind == :field ? 0 : kind == :slice ? 2 : 1 }
      PathbLean.refuse("a call with #{args.size} arguments of #{taken}") unless args.size == taken
      target = @fn.slots.key?(callee.lean) ? "#{@namespace}.#{callee.lean}" : callee.lean

      vals = []
      targets = []          # [root, [place, type]] of the reference arguments
      uses = []
      needs = []
      given = args.dup
      holder = nil          # the place of the last struct argument, whose references the fields after it are
      callee.params.each_with_index do |(kind, type, offset), k|
        arg = given.shift unless kind == :field
        unless @types.ref_fields(type).empty? || kind == :field
          holder = pointer(head(arg) == "byval" ? arg[2] : arg) or PathbLean.refuse("a null reference")
        end
        next if kind == :env

        if kind == :slice
          PathbLean.refuse("a reference into a slice that is returned") if callee.ref
          place, e, u, n, count = slice_arg(arg, given.shift, type)
          targets << [place[0], [place, count ? "A:#{count}:#{@types.slice(type)}" : type], callee.written.include?(k), count]
          vals << e
          uses.concat(u)
          needs.concat(n)
        elsif kind == :ref || kind == :field
          place =
            if kind == :field
              PathbLean.refuse("references in an element of an array") if holder[2]
              @state.env["$#{holder[0]}@#{holder[1] + offset}"] or PathbLean.refuse("a reference in a struct before it is set")
            else
              pointer(arg) or PathbLean.refuse("a null reference")
            end
          e, u, n = read(place, type)
          targets << [place[0], [place, type], callee.written.include?(k)]
          vals << paren(e)
          uses.concat(u)
          needs.concat(n)
        else
          e, t, u = operand(arg)
          PathbLean.refuse("an argument of type #{t} for #{type}") unless t == type
          vals << paren(e)
          uses.concat(u)
          needs.concat(u)
        end
      end
      targets.combination(2) do |a, b|
        next unless a[2] || b[2]

        same = objects(a[0, 2]).product(objects(b[0, 2])).any? { |x, y| overlap?([x, y]) }
        PathbLean.refuse("one object passed twice, and written") if same
      end
      # What the callee writes ends what borrowed it.
      targets.each { |root, _, written| access(root, true) if written }

      if callee.ref
        PathbLean.refuse("a returned reference that is not kept") unless ptr_type
        site = "ref__#{dst.to_s[1..]}"
        name = var(site)
        back = "back_#{site}"
        @type[name] = callee.ref
        gives = targets.map { |_, (_, t), _| lean_type(t) }
        @type[back] = "F:(#{lean_type(callee.ref)} → #{gives.size == 1 ? gives[0] : "(#{gives.join(' × ')})"})"
        # The call ran before on this path (a loop): what was written through that reference goes back first.
        @state.loans.select { |l| l.root == site }.each { |l| give_back(l) }
        @state.dead.delete(site)
        @code << [:call, "(#{name}, #{back})", ([target] + vals).join(" "), [], uses, needs, [name, back]]
        loan = Loan.new(site, back, targets.map { |r, p, _| [r, p] }, false)
        # What the callee itself wrote is in place at once; the reference has not been written through yet.
        written = targets.each_index.select { |i| targets[i][2] }
        apply(loan, written) unless written.empty?
        @state.loans << loan
        @state.env[dst] = [site, 0]
        return
      end
      PathbLean.refuse("a result that is used as a reference") if ptr_type

      names = targets.select { |t| t[2] }.map { "back__#{@fresh += 1}" }
      res = dst || (callee.sret ? "res__#{@fresh += 1}" : "_")
      res = "_" if callee.ret == "void" && !callee.sret
      PathbLean.refuse("the result of a void call is used") if dst && callee.ret == "void"
      parts = [res] + names
      gives = parts - ["_"]
      @code << [:call, tuple(parts), ([target] + vals).join(" "), [], uses, needs, gives]
      targets.select { |t| t[2] }.zip(names).each do |(_, (place, type), _, count), n|
        if count
          @fresh += 1
          back = "vec__#{@fresh}"
          @code << [:call, back, "Rust.toVector #{count} #{n}", [], [n], [n], [back]]
          n = back
        end
        write(place, type, n, [n])
      end
      write(result_place, callee.ret, res, [res]) if callee.sret
    end

    # --- analysis ----------------------------------------------------------------------------------------------

    def writes(st)
      case st[0]
      when :decl then [st[1]]
      when :let then st[1].start_with?("(") ? st[6] : [st[1]]
      when :call then st[6]
      end
    end

    def reads(st)
      st[0] == :decl ? [] : st[4]
    end

    def ref_vars
      @written.map { |r| var(r) }
    end

    def term_reads(term)
      case term[0]
      when :if then term[4]
      when :return then term[2] + (@ref_result ? [] : ref_vars)
      else []
      end
    end

    def analyse
      @succ = @blocks.each_index.to_h { |i| [i, successors(@blocks[i].term)] }
      @reach = []
      work = [0]
      until work.empty?
        id = work.pop
        next if @reach.include?(id)

        @reach << id
        work.concat(@succ[id])
      end
      changed = @reach.flat_map { |id| @blocks[id].stmts.flat_map { |st| st[0] == :decl ? [] : writes(st) } }.to_set
      @written = @ref_roots.select { |r| changed.include?(var(r)) }
      check_initialized
      nil while prune
      @heads = LeanCfg.loop_heads(@succ)
      @joins = LeanCfg.joins(@reach, @succ, @heads)
    end

    def liveness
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
      LeanCfg.liveness(@reach, @succ, use, defs)
    end

    # Take out what no value depends on (mrustc's drop flags, above all): assignments that cannot fail and are not read,
    # a branch whose sides then do the same, and a block that only goes on to another. Whether anything changed.
    def prune
      @live = liveness
      changed = false
      @reach.each do |id|
        b = @blocks[id]
        live = @succ[id].reduce(Set.new) { |acc, s| acc | @live[s] } | term_reads(b.term)
        kept = []
        b.stmts.reverse_each do |st|
          if (st[0] == :decl || (st[0] == :let && st[2].empty?)) && writes(st).none? { |v| live.include?(v) }
            changed = true
            next
          end
          live = (live - writes(st)) | reads(st)
          kept << st
        end
        b.stmts = kept.reverse
      end
      forward = lambda do |id, seen|
        b = @blocks[id]
        b.stmts.empty? && b.term[0] == :goto && !seen.include?(b.term[1]) ? forward.(b.term[1], seen + [b.term[1]]) : id
      end
      @reach.each do |id|
        t = @blocks[id].term
        now =
          case t[0]
          when :goto then [:goto, forward.(t[1], [id])]
          when :if
            yes = forward.(t[2], [id])
            no = forward.(t[3], [id])
            same = yes == no || (@blocks[yes].stmts == @blocks[no].stmts && @blocks[yes].term == @blocks[no].term)
            same ? [:goto, yes] : [:if, t[1], yes, no, t[4]]
          else t
          end
        next if now == t

        @blocks[id].term = now
        changed = true
      end
      renumber if changed
      changed
    end

    # Only the blocks still reached, numbered from 0 in the order they are reached.
    def renumber
      order = [0]
      order.each { |id| successors(@blocks[id].term).each { |s| order << s unless order.include?(s) } }
      at = order.each_with_index.to_h
      @blocks = order.map do |id|
        b = @blocks[id]
        t = b.term
        t = case t[0]
            when :goto then [:goto, at[t[1]]]
            when :if then [:if, t[1], at[t[2]], at[t[3]], t[4]]
            else t
            end
        Block.new(b.stmts, t)
      end
      @succ = @blocks.each_index.to_h { |i| [i, successors(@blocks[i].term)] }
      @reach = @blocks.each_index.to_a
    end

    # Reading a variable, or a field, before it has a value is undefined, and Lean has no such value: on every path to
    # each read there must be a write since the declaration.
    def check_initialized
      entry = { 0 => @param_names.map { |n| var(n) }.to_set }
      work = [0]
      until work.empty?
        id = work.pop
        have = entry[id].dup
        @blocks[id].stmts.each do |st|
          if st[0] == :decl
            have.delete_if { |v| v == st[1] || v.start_with?("#{st[1]}.") }
            next
          end
          check_reads(st[5], have)
          st[6].each do |g|
            have.delete_if { |v| v.start_with?("#{g}.") }
            have << g
          end
        end
        term = @blocks[id].term
        check_reads(term[0] == :if ? term[4] : term[0] == :return ? term[3] + (@ref_result ? [] : ref_vars) : [], have)
        @succ[id].each do |s|
          now = entry[s] ? meet(entry[s], have) : have.dup
          next if now == entry[s]

          entry[s] = now
          work << s
        end
      end
    end

    def meet(a, b)
      (a.select { |x| given?(x, b) } + b.select { |x| given?(x, a) }).to_set
    end

    def given?(name, have)
      return true if have.include?(name)

      parts = name.split(".")
      return true if (1...parts.size).any? { |k| have.include?(parts[0, k].join(".")) }

      type = @type[parts[0]] or return false
      return false if type.start_with?("F:")

      type = @types.at(type, parts.drop(1))
      return false unless @types.record?(type)

      @types.fields(type).all? { |f| given?("#{name}.#{f.name}", have) }
    end

    def check_reads(names, have)
      missing = names.find { |v| !given?(v, have) }
      PathbLean.refuse("#{missing} may be read before it has a value") if missing
    end

    # --- emission ----------------------------------------------------------------------------------------------

    def block_params(id)
      id == 0 ? [] : @live[id].to_a.sort
    end

    def block_name(id)
      "#{@lean}.#{@heads.include?(id) ? 'loop' : 'join'}#{id}"
    end

    def result_type
      parts =
        if @ref_result
          gives = @ref_roots.map { |r| lean_type(@type[var(r)]) }
          [lean_type(@ref_result), "(#{lean_type(@ref_result)} → #{gives.size == 1 ? gives[0] : "(#{gives.join(' × ')})"})"]
        else
          [lean_type(@ret)] + @written.map { |r| lean_type(@type[var(r)]) }
        end
      "#{@lang == 'rust' ? 'Rust' : 'Cxx'}.Result #{parts.size == 1 ? parts[0] : "(#{parts.join(' × ')})"}"
    end

    def goto(id)
      return emit_block(id) unless @joins.include?(id)

      [([block_name(id)] + block_params(id)).join(" ")]
    end

    def emit_block(id)
      @emitted += 1
      PathbLean.refuse("too many paths to write out") if @emitted > 600
      b = @blocks[id]
      b.stmts.flat_map { |st| emit_stmt(st) } + emit_term(b.term)
    end

    def emit_stmt(st)
      case st[0]
      when :decl
        # Only a struct needs a value to start from.
        @types.record?(st[2]) ? ["let #{st[1]} : #{lean_type(st[2])} := default"] : []
      when :let then st[2] + ["let #{st[1]} := #{st[3]}"]
      when :call then ["let #{st[1]} ← #{st[2]}"]
      end
    end

    def emit_term(term)
      case term[0]
      when :goto then goto(term[1])
      when :if
        ["if #{term[1]} then do"] + goto(term[2]).map { |l| "  #{l}" } + ["else do"] + goto(term[3]).map { |l| "  #{l}" }
      when :return
        vals = @ref_result ? term[1] : [term[1][0] || "()"] + ref_vars
        ["pure #{tuple(vals)}"]
      when :fail then [term[1] == "undefined" && @lang == "rust" ? "Rust.fail .undefined" : "Rust.fail .#{term[1]}"]
      end
    end

    # The parameters: the variable each is in, and what the pointers among them point to.
    def enter
      @param_names = []
      @param_regs = {}
      @ref_roots = []
      @params = []
      @seen_by_caller = []  # the objects the parameters point to, which the caller has after the call
      env = {}
      kinds = @fn.body.filter_map { |s| [s[1].to_s, s[2].to_s] if head(s) == "decl" && !s[1].is_a?(Sym) }.to_h
      @prelude = []
      lengths = Set.new
      @fn.params.each_with_index do |(reg, name, node, sret), index|
        PathbLean.refuse("a parameter of a kind that is not followed") unless reg
        next if lengths.include?(index)

        following = @fn.params[index + 1]
        if @lang == "rust" && following && following[1] == "#{name}.len"
          slice_param(reg, name, node, following[0], env)
          lengths << (index + 1)
          next
        end
        # C++'s `this`, which the IR gives as an unnamed first parameter: a reference to the object. A constructor's is
        # the object it makes, as a result is (`sret`), so it must give every field a value.
        if index == 0 && this?(node, name)
          type = @types.pointee(node)
          if PathbLean.constructor?(@fn.name)
            @sret = :constructor
            @ret = type
            env[reg] = ["ret__", 0]
            @type["ret__"] = type
          else
            env[reg] = ["this", 0]
            @params << [:ref, type]
            @ref_roots << "this"
            @param_names << "this"
            @type["this"] = type
          end
          next
        end
        if sret
          @sret = true
          @ret = @types.key(node)
          PathbLean.refuse("a returned struct that holds a reference") unless @types.ref_fields(@ret).empty?
          env[reg] = ["ret__", 0]
          @type["ret__"] = @ret
          next
        end
        if @types.pointer?(node)
          type = @types.pointee(node)
          env[reg] = [name, 0]
          if head(node) != "byval"
            # In C++ a pointer may be null or walk an array; a Rust one is a reference (or one used as one).
            PathbLean.refuse("the pointer parameter #{name}") unless kinds[reg] == "ref" || @lang == "rust"
            kind = :ref
          else
            kind = :val
          end
        else
          type = @types.key(node)
          @param_regs[reg] = name
          kind = :val
        end
        @seen_by_caller << name if kind == :ref
        @type[var(name)] = type
        held = @types.ref_fields(type)
        # A struct of references only has no value to pass.
        if !held.empty? && @types.fields(type).empty?
          @params << [:env, type]
        else
          @params << [kind, type]
          @ref_roots << name if kind == :ref
          @param_names << name
        end
        # Each reference it holds is a reference parameter of its own.
        held.each do |f|
          part = "#{name}_#{f.name}"
          of = @types.pointee(f.type)
          PathbLean.refuse("a reference to a struct that holds references") unless @types.ref_fields(of).empty?
          env["$#{name}@#{f.offset}"] = [part, 0]
          @params << [:field, of, f.offset]
          @ref_roots << part
          @param_names << part
          @type[var(part)] = of
        end
      end
      PathbLean.refuse("a parameter without a name") if @param_names.uniq.size != @param_names.size
      @entry_state = State.new(env, [], Set.new, {})
    end

    # A slice reference comes as its pointer and its length: the elements are an array, and the length is its size.
    def slice_param(reg, name, node, length_reg, env)
      elem = @types.pointee(node)
      PathbLean.refuse("a slice of references") unless @types.ref_fields(elem).empty?
      root = "#{name}_s"
      length = "#{name}_len"
      env[reg] = [root, 0]
      @type[root] = "V:#{elem}"
      @params << [:slice, "V:#{elem}"]
      @ref_roots << root
      @seen_by_caller << root
      @param_names << root
      @param_regs[length_reg] = length
      @type[length] = "u64"
      # The variable the two words are put in.
      words = @type[var(name)] = @types.key(@fn.slots.fetch(name) { PathbLean.refuse("a slice parameter without a variable") })
      @prelude << [:decl, var(name), words]
      @prelude << [:let, length, [], "UInt64.ofNat #{root}.size", [root], [root], [length]]
    end

    def this?(node, name)
      return false unless @lang == "c++" && name == "tmp" && @fn.name.start_with?("_ZN") && head(node) == "const"

      head(node[1]) == "ptr" && @types.pointer?(node)
    end

    # [the Lean text, what a caller needs to know]
    def translate
      @sret = false
      @ref_result = nil
      if @types.pointer?(@fn.ret)
        @ref_result = @types.pointee(@fn.ret)
        @ret = "void"
      else
        @ret = @types.key(@fn.ret)
        PathbLean.refuse("a returned struct that holds a reference") unless @types.ref_fields(@ret).empty?
      end
      enter
      @void = @ret == "void" && !@ref_result
      @void = true if @sret
      if @ref_result && @ref_roots.empty?
        PathbLean.refuse("a returned reference with no reference parameter to borrow from")
      end
      # A function may call itself: which reference parameters it writes is known only once it is written out, so
      # assume each.
      all_refs = @params.each_index.select { |k| %i[ref field slice].include?(@params[k][0]) }
      @done = @done.merge(@fn.name => Done.new(@lean, @params, all_refs, @ret, @ref_result, @sret))
      flatten
      find_live_pointers
      @fresh = 0
      specialise
      analyse
      written = all_refs.select { |k| @written.include?(@ref_roots[all_refs.index(k)]) }
      recursive = @blocks.any? { |b| b.stmts.any? { |st| st[0] == :call && [@lean, "#{@namespace}.#{@lean}"].include?(st[2].split.first) } }
      PathbLean.refuse("a recursive function that does not write a reference parameter it has") if recursive && written != all_refs && !@ref_result
      names = {}
      units = {}
      @emitted = 0
      @joins.each do |id|
        params = block_params(id).map { |v| " (#{v} : #{lean_type(@type.fetch(v))})" }
        units[id] = ["#{block_name(id)}#{params.join} : #{result_type}", emit_block(id)]
        names[id] = block_name(id)
      end
      signature = @param_names.zip(@params.reject { |k, _| k == :env }).map { |n, (_, t)| " (#{var(n)} : #{lean_type(t)})" }.join
      units[0] = ["#{@lean}#{signature} : #{result_type}", emit_block(0)]
      names[0] = @lean
      info = Done.new(@lean, @params, written, @ret, @ref_result, @sret)
      doc = @lang == "rust" ? (PathbLean.rust_name(@fn.name) || @fn.name) : PathbProof::IRParse.demangle(@fn.name)
      [LeanCfg.order(units, names, doc), info]
    end
  end

  # Whether a mangled C++ name is a constructor's.
  def self.constructor?(sym)
    parts = PathbProof::IRParse.demangle(sym).sub(/\(.*\z/, "").split("::")
    parts.size > 1 && parts[-1] == parts[-2]
  end

  # The name of a function in Lean: its unqualified name, numbered when two have the same.
  def self.function_name(sym, taken, lang)
    base = lang == "rust" ? rust_name(sym) : PathbProof::IRParse.demangle(sym).sub(/\(.*\z/, "").split("::").last
    base = "#{base}_new" if lang == "c++" && constructor?(sym)
    base = (base || sym).gsub(/[^A-Za-z0-9_]/, "_")
    name = base
    k = 1
    name = "#{base}_#{k += 1}" while taken.include?(name)
    taken << name << lean_name(name)
    lean_name(name)
  end

  # The Lean module for the IR of a translation unit.
  # `abstracted`: for Rust, the functions the checker's IR only approximates, name => why.
  def self.translate(ir, namespace, lang, names = {}, abstracted = {})
    forms = PathbProof::Sexp.parse_sexps(ir)
    data = PathbProof::IRParse.parse_module(ir).layout
    types = Types.new(forms, data, lang, names)
    taken = Set.new(types.lean_names)
    pending = forms.select { |f| head(f) == "function" }.map do |f|
      function(f, function_name(text(f[1]), taken, lang))
    end
    # The checker's obligations stand for drops whose glue is not called here: that loses nothing unless the program
    # has a `Drop` of its own (an impl for a type of the program, or an obligation the checker marks `deep`).
    own_drops = pending.any? do |fn|
      fn.name.match?(/\AZRQG\d+cD3bin.*3ops4drop4Drop0g/) || fn.obligations.any? { |o| o.last.to_s == "deep" }
    end
    # The checker's IR has library functions with stand-in bodies, which say what they may do with references and not
    # what they compute: only the program's own functions are translated.
    pending.select! { |fn| fn.name.match?(/\AZR[A-Z]*G\d+cD3bin/) } if lang == "rust"
    done = {}
    why = {}
    bodies = []
    loop do
      progress = false
      pending.dup.each do |fn|
        used = types.used.dup
        begin
          PathbLean.refuse("the checker's IR only approximates it: #{abstracted[fn.name]}") if abstracted[fn.name]
          PathbLean.refuse("a value dropped in a program with a Drop of its own") if own_drops && !fn.obligations.empty?
          body, info = Translator.new(fn, done, types, lang, namespace).translate
        rescue Refused => e
          why[fn.lean] = e.message
          types.used.replace(used)
          next
        end
        done[fn.name] = info
        bodies << body
        pending.delete(fn)
        progress = true
      end
      break unless progress
    end
    skipped = pending.map { |fn| "-- not translated: #{fn.lean} (#{why[fn.lean]})" }
    out = +"import RustModel\n\n-- Written by scripts/pathb-to-lean.rb from borrow-checked Path B IR. Do not edit.\n"
    out << "-- A result is a value, a failure (undefined behaviour or a panic), or divergence (lean/RustModel).\n"
    out << "-- A reference parameter is a value, and one the function writes is returned after the result. A returned\n"
    out << "-- reference is its value and a backward function giving the reference parameters from its last value.\n"
    out << "-- A theorem says nothing about a call that passes one object twice and writes it.\n\n"
    out << "namespace #{namespace}\n\n-- A definition keeps the program's locals, used or not.\nset_option linter.unusedVariables false\n\n"
    out << types.declarations << bodies.join
    out << skipped.join("\n") << "\n\n" unless skipped.empty?
    out << "end #{namespace}\n"
    [out, done.values.map(&:lean), skipped]
  end

  # The field names of each struct of the program, from mrustc's HIR dump.
  def self.field_names(hir)
    hir.scan(/^struct (\w+)[^\n]*\n\{\n(.*?)^\}/m).to_h { |name, body| [name, body.lines.filter_map { |l| l[/(\w+): /, 1] }] }
  end

  # The IR the checker reads, for a source file. Exits with the front end's status.
  def self.front_end(root, src, lang, std, tmp)
    if lang == "rust"
      out, status = Open3.capture2e({ "MRUSTC_BORROWCK_KEEP" => tmp }, "ruby", File.join(root, "scripts/mrustc-borrowck.rb"), src)
      finish(out, status.exitstatus)
      values(root, tmp)
    else
      # Signed overflow is undefined, so ask for the checked operations instead of the wrapping ones nfcxx compiles with.
      env = { "NFCXX_PATHB_BORROW" => "1", "NFCXX_IR_OVERFLOW" => "trap", "NFCXX_IR_NSW" => nil }
      ir, err, status = Open3.capture3(env, "ruby", File.join(root, "scripts/pathb-dump.rb"), "--ir", "-std=#{std}", src)
      finish(err, status.success? ? 0 : 1)
      path = File.join(tmp, "prog.ir")
      File.write(path, ir)
      check(root, path)
      path
    end
  end

  # The checker's IR drops a slice's indexes. The same dump lowered with them is what is translated.
  def self.values(root, tmp)
    path = File.join(tmp, "prog.values.ir")
    out, status = Open3.capture2e("ruby", File.join(root, "scripts/monomir-to-pathb.rb"), "--borrow", "--values",
                                  "--hir", File.join(tmp, "prog_2_hir.rs"), "--ast", File.join(tmp, "prog_1_ast.rs"),
                                  "--abstracted", File.join(tmp, "prog.values.abstracted"), File.join(tmp, "prog.mir"), path)
    finish(out, status.success? ? 0 : 4)
    path
  end

  def self.check(root, path)
    out, status = Open3.capture2e(File.join(root, "scripts/mrb.rb"), File.join(root, "scripts/pathb-borrowck.rb"),
                                  "--infer-loan-ends", "--infer-summaries", path)
    finish(out.lines.reject { |l| l.start_with?("inferred: ") }.join, status.exitstatus || 4)
  end

  def self.finish(output, status)
    return if status == 0

    warn output
    warn "pathb-to-lean: the borrow checker did not accept the program (status #{status})"
    exit status
  end
end

if $PROGRAM_NAME == __FILE__
  root = File.expand_path(File.join(File.dirname($0), ".."))
  out_path = namespace = src = ir_path = lang = nil
  std = "c++20"
  args = ARGV.dup
  until args.empty?
    a = args.shift
    case a
    when "-o" then out_path = args.shift
    when "--namespace" then namespace = args.shift
    when "--std" then std = args.shift
    when "--ir" then ir_path = args.shift
    when "--lang" then lang = args.shift
    else src = a
    end
  end
  lang ||= src && (src.end_with?(".rs") ? "rust" : "c++")
  unless (src || ir_path) && %w[c++ rust].include?(lang)
    warn "usage: scripts/pathb-to-lean.rb prog.cpp|prog.rs [-o out.lean] [--namespace NAME] [--std STD] | --ir prog.ir --lang c++|rust"
    exit 4
  end
  namespace ||= File.basename(src || ir_path, ".*").split(/[^A-Za-z0-9]+/).reject(&:empty?).map(&:capitalize).join
  Dir.mktmpdir do |tmp|
    if ir_path
      PathbLean.check(root, ir_path)
    else
      ir_path = PathbLean.front_end(root, src, lang, std, tmp)
    end
    hir = ir_path.sub(/(\.values)?\.ir\z/, "_2_hir.rs")
    names = lang == "rust" && File.file?(hir) ? PathbLean.field_names(File.binread(hir).force_encoding("UTF-8").scrub) : {}
    abstracted = {}
    if lang == "rust"
      list = ir_path.sub(/\.ir\z/, ".abstracted")
      unless File.file?(list)
        warn "pathb-to-lean: no #{list}: a Rust dump is translated only with the list of what it approximates"
        exit 4
      end
      abstracted = File.readlines(list, chomp: true).to_h { |l| l.split("\t", 2) }
    end
    lean, done, skipped = PathbLean.translate(File.binread(ir_path).force_encoding("UTF-8").scrub, namespace, lang, names,
                                              abstracted)
    out_path ? File.write(out_path, lean) : print(lean)
    warn "pathb-to-lean: #{done.size} functions written, #{skipped.size} left out"
  end
end
