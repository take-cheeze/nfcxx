# frozen_string_literal: true

require 'set'
require_relative 'bytecode_ir'
require_relative 'static_dispatch_symbol_uses'

# RESPOND_TO_NAMES (closed only): every name a `respond_to?` of the closed world can be asked about, or nil when some
# query may take a name this cannot list. RESPOND_TO_PHANTOM answers respond_to? for a left-out method from the
# LEFT_OUT_TABLE streams, so a VM-free build needs a stream row only for a name in this set (CodeGen#phantom_free?).
#
# A query's name is a literal, or a positional parameter of a method whose every call passes a literal there, followed
# through any number of such forwarders (`LCF.field?(obj, :name)`). A forwarder is found by name: every send of that
# name in the engine and core Ruby is a call, so one that passes anything else refuses. Nothing else may call it: no
# lookup takes its name (SYMBOL_USES' +lookups+: send, method, `&:name`), no alias renames it, neither a native nor the
# core Ruby spells it (+outside+), and it is an identifier (no operator instruction dispatches it). A name may also be
# read out of a frozen literal table (Table: a constant, or an Array literal indexed at once), come from a block a core
# iterator runs over one, or be what a method returns when it returns nothing else (RETURN_NODES). The generated code's
# own respond_to? calls take a register of the compiled bytecode or a name interned from a literal, which the C
# literal scan already keeps registered.
module StaticDispatchRespondToNames
  QUERY = 'respond_to?'
  IDENTIFIER = /\A[a-z_][A-Za-z0-9_]*[?!]?\z/
  # The natives that may spell respond_to?: its definition, and the compiler emitting a send of it (a bytecode send).
  NATIVE_QUERY_FILES = %w[src/kernel.c mrbgems/mruby-compiler/core/codegen.c].freeze
  NATIVE_QUERY = /"respond_to\?"|MRB_SYM_Q\(\s*respond_to\s*\)/
  # A generated respond_to? whose name is the compiled bytecode's register, or the runtime's forwarding of its own
  # argument (bc2cpp_mrb_respond_to, a copied obj_respond_to).
  GENERATED_CALL = /\bmrb_respond_to\s*\(/
  GENERATED_REGISTER = /\A(?:mrb_symbol\([ra]\d+\)|\(mrb_sym\)\(\(\([ra]\d+\)\.w\) >> 2\)|id|mid)\z/

  module_function

  # +groups+: [{ ireps: label => irep, name_of: method-body label => method name, owner_of: (the engine's) label =>
  # owner }]; +natives+: native source paths
  # under +root+ (the world root); +gens+: the generated code; +outside+: the names the natives and the Ruby outside
  # the world spell (outside_world_tokens); +lookups+: SYMBOL_USES' names, before any block site is covered. A Set of
  # names, or nil; +why+ receives the reasons for nil.
  def names(groups, lookups:, natives: [], root: '.', gens: [], outside: Set.new, why: [])
    return refuse(why, 'SYMBOL_USES does not hold') unless lookups

    return refuse(why, 'a native spells respond_to?') unless natives_quiet?(natives, root)

    found = Set.new
    return refuse(why, 'a generated respond_to? takes a name of its own') unless generated_names(gens, found)

    index = build_index(groups).merge(outside: outside, lookups: lookups)
    return refuse(why, 'a lookup, an alias or a Ruby definition names respond_to?') if
      lookups.include?(QUERY) || index[:aliased].include?(QUERY) || index[:bodies].include?(QUERY)

    # [name, position, fewest, most arguments]: a call outside that count raises before the forwarder runs.
    queue = [[QUERY, 0, 1, 2]]
    seen = Set.new
    until queue.empty?
      item = queue.shift
      name, pos, fewest, most = item
      next unless seen.add?(item)

      index[:calls].fetch(name, []).each do |irep, program, idx, insn|
        count = positional_count(insn)
        next if count && !insn.keyword_splat? && most && !count.between?(fewest, most)
        next if argument_names(irep, program, idx, insn, pos, index, found, queue)

        file = irep.respond_to?(:file) && irep.file ? File.basename(irep.file.to_s) : irep.label
        why << "argument #{pos} of #{name} in #{index[:method_of][irep] || 'a block or body'} (#{file}:#{insn.lineno})"
      end
    end
    why.empty? ? found : nil
  end

  def refuse(why, reason)
    why << reason
    nil
  end

  # Whether no native spells respond_to? outside NATIVE_QUERY_FILES (a native passing it a name of its own).
  def natives_quiet?(natives, root)
    base = "#{File.expand_path(root)}/"
    third = "#{base}3rd/mruby/"
    natives.all? do |path|
      rel = path.start_with?(third) ? path.delete_prefix(third) : path.delete_prefix(base)
      NATIVE_QUERY_FILES.include?(rel) || !File.read(path, encoding: 'BINARY').scrub.match?(NATIVE_QUERY)
    end
  end

  # Adds the names the generated code's respond_to? calls intern from literals; false for any other name argument.
  def generated_names(gens, found)
    gens.all? do |gen|
      generated_calls(gen).all? do |args|
        next true if args.size != 3 || args.first.start_with?('mrb_state') || args[2].match?(GENERATED_REGISTER)

        lit = gen[/\b#{Regexp.escape(args[2])}\s*=\s*mrb_intern_lit\(\s*\w+\s*,\s*"([^"\\]+)"\s*\)/, 1] if args[2].match?(/\A\w+\z/)
        lit ? found << lit : false
      end
    end
  end

  # The top-level arguments of each `mrb_respond_to(...)` in +gen+, stripped.
  def generated_calls(gen)
    out = []
    pos = 0
    while (at = gen.index(GENERATED_CALL, pos))
      depth = 0
      args = [+'']
      i = gen.index('(', at)
      while (i += 1) < gen.size
        c = gen[i]
        break if c == ')' && depth.zero?

        depth += 1 if c == '('
        depth -= 1 if c == ')'
        c == ',' && depth.zero? ? args << +'' : args.last << c
      end
      out << args.map(&:strip)
      pos = i
    end
    out
  end

  # calls: name => [[irep, program, index, insn]] of every send of the name and every `super` in a method of it;
  # aliased: both names of every alias (nil when an alias_method takes a name that is no literal); bodies: the names
  # methods are defined under. The rest serves the tables (see Table): bodies_of, block_sites (a block => its
  # [parent, index, send], nil unless every BLOCK of it is the block of the send right after), block_returns (methods
  # a block of which returns from), const_defs (a name => its SETCONSTs; a class or module of the name counts too),
  # symbols (every Symbol and String literal), core_redefined (whether a group with +owner_of+ may change what an
  # INDEX_READER or ITERATOR of a core Array or Hash does).
  def build_index(groups)
    calls = Hash.new { |h, k| h[k] = [] }
    aliased = Set.new
    bodies = Set.new
    method_of = {}.compare_by_identity
    parent_of = {}.compare_by_identity
    bodies_of = Hash.new { |h, k| h[k] = [] }
    block_sites = {}.compare_by_identity
    block_returns = Set.new.compare_by_identity
    const_defs = Hash.new { |h, k| h[k] = [] }
    symbols = Set.new
    const_missing = false
    mixed_in = Set.new
    core_redefined = false
    groups.each do |group|
      bodies.merge(group[:name_of].values)
      group[:ireps].each_value do |irep|
        name = group[:name_of][irep.label]
        if name
          method_of[irep] = name
          bodies_of[name] << irep
        end
        irep.reps.each { |child| parent_of[group[:ireps][child]] = irep if group[:ireps][child] }
      end
    end
    groups.each do |group|
      group[:ireps].each_value do |irep|
        program = BytecodeIR.for(irep)
        program.instructions.each do |ins|
          insn = ins.source
          case insn.op
          when :ALIAS
            aliased&.merge([insn.sym.to_s, insn.first_of(:name)&.value.to_s])
          when :SUPER
            calls[method_of[irep]] << [irep, program, ins.index, insn] if method_of[irep]
          when :BLOCK, :LAMBDA
            child = group[:ireps][irep.reps[insn.block_index.to_i]]
            next unless child

            site = block_site(program, ins.index, insn)
            prior = block_sites.key?(child) ? block_sites[child] : []
            block_sites[child] = prior && site ? prior + [[irep, *site]] : nil
          when :RETURN_BLK
            up = irep
            up = parent_of[up] while up && !method_of[up]
            block_returns << up if up
          when :SETCONST, :SETMCNST then const_defs[insn.const_name.to_s] << [irep, ins.index, insn]
          when :CLASS, :MODULE then const_defs[insn.sym.to_s] << nil
          when :LOADSYM, :STRING, *POOL_NAMES
            value = POOL_NAMES.include?(insn.op) ? fstring(irep, insn) : StaticDispatchSymbolUses.literal_name(irep, insn)
            if value.nil? then symbols = ALL
            elsif !symbols.equal?(ALL) then symbols << value.to_s
            end
          else
            next unless BytecodeIR::Ops::SEND_FAMILY.include?(insn.op)

            calls[insn.sym.to_s] << [irep, program, ins.index, insn]
            aliased = alias_method_names(irep, program, ins.index, insn, aliased) if aliased && insn.sym.to_s == 'alias_method'
            if group[:owner_of] && MIXINS.include?(insn.sym.to_s)
              args = mixin_names(irep, program, ins.index, insn)
              args ? mixed_in.merge(args) : core_redefined = true
            end
          end
        end
      end
      next unless group[:owner_of]

      group[:owner_of].each do |label, owner|
        name = group[:name_of][label]
        const_missing ||= name == 'const_missing'
        next unless CORE_NAMES.include?(name)

        last = owner.to_s.delete_suffix('.singleton').split('::').last
        core_redefined ||= CORE_OWNERS.include?(owner.to_s) || mixed_in.include?(last)
      end
    end
    calls.default_proc = nil
    bodies_of.default_proc = nil
    const_defs.default = []
    bodies_of.default = []
    { calls: calls, aliased: aliased || ALL, bodies: bodies, method_of: method_of, parent_of: parent_of,
      bodies_of: bodies_of, block_sites: block_sites, block_returns: block_returns, const_defs: const_defs,
      symbols: symbols, core_redefined: core_redefined, method_missing: bodies.include?('method_missing'),
      const_set: calls.key?('const_set') || const_missing, const_cache: {}, return_cache: {} }
  end

  # The sends that put a module's methods in front of a class's own.
  MIXINS = %w[include prepend extend].freeze

  # The constant names a mixin call passes, or nil when one is not a constant.
  def mixin_names(irep, program, idx, insn)
    count = positional_count(insn)
    return nil unless count

    (1..count).flat_map do |k|
      prods = BytecodeIR.producers(irep, idx, insn.reg.to_i + k)
      return nil if prods.nil? || prods.empty? || prods.any?(&:entry?)

      prods.map do |p|
        src = program.source_at(p.index)
        return nil unless %i[GETCONST GETMCNST].include?(src.op)

        src.const_name.to_s
      end
    end
  end

  # [index, send] when the BLOCK at +at+ is the block of a SENDB right after it, else nil.
  def block_site(program, at, insn)
    return nil unless insn.op == :BLOCK

    send = program.source_at(at + 1)
    return nil unless send&.op == :SENDB && !send.keyword_arguments? && !send.keyword_splat?

    count = positional_count(send)
    count && send.reg.to_i + count + 1 == insn.reg.to_i ? [at + 1, send] : nil
  end

  # Stands for every name when an alias_method's names are unknown.
  ALL = Class.new { def include?(_name) = true }.new.freeze

  # +aliased+ with the names an alias_method call gives, or nil when one is not a literal.
  def alias_method_names(irep, program, idx, insn, aliased)
    return nil unless insn.argc_operand && !insn.positional_splat?

    (1..insn.argc.to_i).each do |k|
      ops = writers(irep, program, idx, insn.reg.to_i + k)
      return nil unless ops&.all? { |op, value| %i[LOADSYM STRING].include?(op) && value }

      ops.each { |_, value| aliased << value.to_s }
    end
    aliased
  end


  # [op, value] of each definition of +reg+ reaching +index+: a literal's name, or [:param, reg] for the value the
  # frame was entered with.
  def writers(irep, program, index, reg)
    prods = BytecodeIR.producers(irep, index, reg)
    return StaticDispatchSymbolUses.writers(irep, program, index, reg) if prods.nil? || prods.empty?

    prods.map do |p|
      next [:param, p.reg.to_i] if p.entry?

      src = program.source_at(p.index)
      next [:GETUPVAR, p.index] if src.op == :GETUPVAR

      [src.op, StaticDispatchSymbolUses.literal_name(irep, src)]
    end
  end

  # Queues the method parameter at +reg+ of +irep+ as a forwarder's position; false unless +irep+ is a method body
  # entered with a plain positional parameter there, under a name only its sends can call.
  def forwarder(irep, program, reg, index, queue)
    name = index[:method_of][irep]
    return false unless name&.match?(IDENTIFIER) && !index[:lookups].include?(name) && !index[:aliased].include?(name) &&
                        !index[:outside].include?(name)

    enter = program.instructions.first&.source
    return false unless enter&.op == :ENTER

    req, opt, rest, post, key, kdict = enter.enter_fields.first(6).map(&:to_i)
    return false unless post.zero? && key.zero? && kdict.zero? && reg.between?(1, req + opt)

    queue << [name, reg - 1, req, rest.zero? ? req + opt : nil]
    true
  end
  # A value a name can come from besides a literal at the call: a literal leaf (+name+ nil for one that is no name: an
  # Integer, nil, true), a mutable String literal of a constant (whose contents a holder may change), a literal Array or
  # Hash a constant holds (+values+: the elements, or the Hash's values; +keys+: the Hash's keys), or a container whose
  # contents are not followed (a fresh slice or pair). Only a frozen table is read into: nothing changes its elements.
  Leaf = Struct.new(:name)
  MutableString = Struct.new(:name)
  Table = Struct.new(:kind, :keys, :values, :frozen)
  OPAQUE = :opaque
  NONE = Leaf.new(nil).freeze

  # The core Array/Hash readers the tables are followed through: each answers an element (a Hash's value) or nil, or,
  # for an Array index that may be a Range, a fresh slice.
  INDEX_READERS = %w[[] fetch first last].freeze
  # The core iterators whose block a table's element reaches. One yielding a single value hands a block of several
  # parameters an Array element's elements (auto-splat); the others yield [element position, what the other is].
  SINGLE_YIELD = %w[each map collect flat_map select filter reject filter_map find detect find_index any? all? none?
                    count sum min_by max_by sort_by group_by partition].to_set.freeze
  PAIR_YIELD = { 'each_with_index' => [1, :index], 'each_with_object' => [1, :memo], 'reduce' => [2, :memo],
                 'inject' => [2, :memo] }.freeze
  ITERATORS = (SINGLE_YIELD | PAIR_YIELD.keys).freeze
  # The classes whose methods INDEX_READERS and ITERATORS rely on; a Ruby definition of one of those names in them
  # stops the tables from being followed.
  CORE_OWNERS = %w[Array Hash Enumerable Object Kernel BasicObject].freeze
  CORE_NAMES = (ITERATORS | INDEX_READERS | ['freeze']).freeze

  # Positional argument count of a call, nil for a splat.
  def positional_count(insn)
    return insn.positional_splat? ? nil : insn.argc.to_i if insn.argc_operand

    BytecodeIR::Ops::ZERO_ARG_SEND.include?(insn.op) ? 0 : nil
  end

  # Adds what the call's argument +pos+ can name to +found+, queueing a forwarder's own parameter; false when it may be
  # anything else.
  def argument_names(irep, program, idx, insn, pos, index, found, queue)
    return false unless BytecodeIR::Ops::CALL.include?(insn.op)
    return false if insn.positional_splat? || insn.keyword_splat?

    count = positional_count(insn)
    return false unless count
    return true if pos >= count

    names_at(irep, program, idx, insn.reg.to_i + 1 + pos, index, found, queue)
  end

  # Adds the names the read of +reg+ at +at+ can hold to +found+; a method parameter queues its forwarder.
  def names_at(irep, program, at, reg, index, found, queue)
    prods = BytecodeIR.producers(irep, at, reg)
    if prods.nil? || prods.empty?
      ops = StaticDispatchSymbolUses.writers(irep, program, at, reg)
      return ops&.all? { |op, value| literal_names(op, value, found) } || false
    end

    prods.all? do |p|
      next entry_names(irep, program, p.reg.to_i, index, found, queue) if p.entry?

      src = program.source_at(p.index)
      case src.op
      when :GETUPVAR then upvar_names(irep, program, p.index, index, found, queue)
      when *StaticDispatchSymbolUses::LITERAL_OPS, *POOL_NAMES
        literal_names(src.op, POOL_NAMES.include?(src.op) ? fstring(irep, src) : StaticDispatchSymbolUses.literal_name(irep, src),
                      found)
      else add_names(node_of(irep, program, p.index, src, index), found)
      end
    end
  end

  def literal_names(op, value, found)
    return StaticDispatchSymbolUses::LITERAL_OPS.include?(op) unless %i[LOADSYM STRING FSTRING SYMBOL].include?(op)

    value ? found << value.to_s : false
  end

  # The literals whose name is a pool String: a frozen String, and a Symbol (`%i[...]`, `:"..."`) spelled there.
  POOL_NAMES = %i[FSTRING SYMBOL].freeze

  def fstring(irep, src)
    literal = irep.pool[src.pool_index]
    literal.is_a?(String) ? literal : nil
  end

  # A frame's entry value: a method's parameter is a forwarder's, a block's the element its iterator yields.
  def entry_names(irep, program, reg, index, found, queue)
    return forwarder(irep, program, reg, index, queue) if index[:method_of][irep]

    add_names(block_param(irep, reg, index), found)
  end

  # A block's read of a variable of a frame around it, when nothing but that frame's entry writes it.
  def upvar_names(irep, program, at, index, found, queue)
    target, reg = upvar_target(irep, program, at, index)
    return false unless target

    entry_names(target, BytecodeIR.for(target), reg, index, found, queue)
  end

  def upvar_target(irep, program, at, index)
    reg, level = program.source_at(at).upvar_ref
    return nil unless reg

    target = irep
    (level + 1).times { target = target && index[:parent_of][target] }
    return nil unless target && !BytecodeIR.own_upvar_written_regs(target).include?(reg)

    outer = BytecodeIR.for(target)
    return nil if outer.instructions.drop(1).any? { |i| outer.may_write?(i.source, reg) }

    [target, reg]
  end

  # Adds the names of +nodes+ (nil: unknown) to +found+; false when one may be a name it cannot list.
  def add_names(nodes, found)
    return false unless nodes

    nodes.all? do |node|
      case node
      when Leaf then node.name ? found << node.name : true
      when MutableString then false
      else true # a container is no name
      end
    end
  end

  # The nodes the read of +reg+ at +at+ can hold, or nil.
  def nodes_at(irep, program, at, reg, index)
    prods = BytecodeIR.producers(irep, at, reg)
    return nil if prods.nil? || prods.empty?

    prods.each_with_object(Set.new) do |p, out|
      nodes = if p.entry?
                index[:method_of][irep] ? nil : block_param(irep, p.reg.to_i, index)
              elsif (src = program.source_at(p.index)).op == :GETUPVAR
                target, treg = upvar_target(irep, program, p.index, index)
                target && !index[:method_of][target] ? block_param(target, treg, index) : nil
              elsif src.op == :ARRAY && src.reg.to_i == reg && unaliased?(program, p.index, at, reg)
                array_table(irep, program, p.index, src, index, frozen: true)
              else
                node_of(irep, program, p.index, src, index)
              end
      return nil unless nodes

      out.merge(nodes)
    end
  end

  # The nodes the instruction +src+ at +at+ writes, or nil.
  def node_of(irep, program, at, src, index)
    case src.op
    when :LOADSYM then Set[Leaf.new(src.sym.to_s)]
    when *POOL_NAMES then (s = fstring(irep, src)) && Set[Leaf.new(s)]
    when :STRING then (s = StaticDispatchSymbolUses.literal_name(irep, src)) && Set[MutableString.new(s)]
    when *StaticDispatchSymbolUses::LITERAL_OPS then src.op == :LOADSELF ? nil : Set[NONE]
    when :GETCONST, :GETMCNST then const_nodes(src.const_name.to_s, index)
    when :GETIDX then indexed(nodes_at(irep, program, at, src.reg.to_i, index), int_at?(irep, program, at, src.reg.to_i + 1))
    when :GETIDX0 then indexed(nodes_at(irep, program, at, src.first_kind(:idx0).value.to_i, index), true)
    when :AREF then indexed(nodes_at(irep, program, at, src.typed[1].value.to_i, index), true)
    when :SEND, :SEND0 then sent(irep, program, at, src, index)
    when :SSEND, :SSEND0 then returned(src.sym.to_s, positional_count(src), index)
    end
  end

  # An INDEX_READER (or `freeze`) of a table, or a call answered by RETURN_NODES.
  def sent(irep, program, at, src, index)
    name = src.sym.to_s
    argc = positional_count(src)
    return nil if argc.nil? || src.keyword_arguments?
    return returned(name, argc, index) unless INDEX_READERS.include?(name) || name == 'freeze'
    return nil if index[:core_redefined]

    recv = nodes_at(irep, program, at, src.reg.to_i, index)
    case [name, argc]
    when ['freeze', 0] then recv
    when ['[]', 1] then indexed(recv, int_at?(irep, program, at, src.reg.to_i + 1))
    when ['fetch', 1] then indexed(recv, true)
    when ['first', 0], ['last', 0] then recv&.all? { |n| n.is_a?(Table) && n.kind == :array } ? indexed(recv, true) : nil
    end
  end

  # What reading an element of +nodes+ answers: a frozen table's elements (or a Hash's values) and nil, and, for an
  # Array index that may be a Range, a fresh slice.
  def indexed(nodes, int)
    return nil unless nodes

    nodes.each_with_object(Set[NONE]) do |node, out|
      case node
      when Table
        return nil unless node.frozen

        out.merge(node.values)
        out << OPAQUE if node.kind == :array && !int
      when Leaf
        return nil if node.name # String#[] and Symbol#[] answer a substring
      else return nil
      end
    end
  end

  # Whether the read of +reg+ at +at+ is an Integer literal.
  def int_at?(irep, program, at, reg)
    prods = BytecodeIR.producers(irep, at, reg)
    !prods.nil? && !prods.empty? &&
      prods.all? { |p| !p.entry? && BytecodeIR::Ops::LOADI_OPS.include?(program.source_at(p.index).op) }
  end

  # The nodes a block's parameter +reg+ can hold: the elements of the frozen tables its only call iterates. The block's
  # every BLOCK must hand it straight to a core ITERATOR, so nothing else can call it.
  def block_param(irep, reg, index)
    return nil if index[:core_redefined]

    enter = BytecodeIR.for(irep).instructions.first&.source
    return nil unless enter&.op == :ENTER

    req, opt, rest, post, key, kdict = enter.enter_fields.first(6).map(&:to_i)
    return nil unless opt.zero? && rest.zero? && post.zero? && key.zero? && kdict.zero? && reg.between?(1, req)

    sites = index[:block_sites][irep]
    return nil if sites.nil? || sites.empty?

    sites.each_with_object(Set.new) do |(parent, at, send), out|
      name = send.sym.to_s
      return nil unless ITERATORS.include?(name)

      position, other = PAIR_YIELD[name]
      next out << NONE if position && position != reg && other == :index
      return nil if position && position != reg

      recv = nodes_at(parent, BytecodeIR.for(parent), at, send.reg.to_i, index)
      return nil unless recv

      recv.each do |node|
        return nil unless node.is_a?(Table) && node.frozen

        yielded = elements(node, splat: !position && req > 1)
        return nil unless yielded

        out.merge(yielded)
      end
    end
  end

  # What iterating a frozen table yields: an Array's elements, or with +splat+ the elements of the Arrays among them;
  # for a Hash, its keys, values and pairs. nil when a splatted Array is mutable.
  def elements(table, splat:)
    return table.keys | table.values | Set[OPAQUE, NONE] if table.kind == :hash
    return table.values | Set[NONE] unless splat

    table.values.each_with_object(Set[NONE]) do |node, out|
      next out << node unless node.is_a?(Table) && node.kind == :array
      return nil unless node.frozen

      out.merge(node.values)
    end
  end

  # The nodes of constant +name+: the literal of its one assignment in the world, or nil.
  def const_nodes(name, index)
    cache = index[:const_cache]
    return cache[name] if cache.key?(name)

    cache[name] = nil # a cycle is unknown
    defs = index[:const_defs][name]
    cache[name] = if defs.size == 1 && !index[:outside].include?(name) && !index[:const_set]
                    irep, at, insn = defs.first
                    built(irep, BytecodeIR.for(irep), at, insn.reg_operand.to_i, index)
                  end
  end

  # The value of +reg+ read at +at+ while a constant is built: literals, Arrays, Hashes, `freeze` and other constants.
  def built(irep, program, at, reg, index)
    prods = BytecodeIR.producers(irep, at, reg)
    return nil unless prods && prods.size == 1 && !prods.first.entry?

    i = prods.first.index
    src = program.source_at(i)
    case src.op
    when :SEND0
      return nil unless src.sym.to_s == 'freeze' && !index[:core_redefined]

      inner = built(irep, program, i, src.reg.to_i, index)
      inner&.to_set do |n|
        case n
        when Table then Table.new(n.kind, n.keys, n.values, true)
        when MutableString then Leaf.new(n.name)
        else n
        end
      end
    when :ARRAY then array_table(irep, program, i, src, index, frozen: false)
    when :HASH
      pairs = (0...src.typed[1].value.to_i).map do |k|
        key = built(irep, program, i, src.reg.to_i + 2 * k, index)
        value = built(irep, program, i, src.reg.to_i + 2 * k + 1, index)
        return nil unless key && value

        [key, value]
      end
      Set[Table.new(:hash, pairs.map(&:first).reduce(Set.new, :|), pairs.map(&:last).reduce(Set.new, :|), false)]
    else
      node_of(irep, program, i, src, index) if (StaticDispatchSymbolUses::LITERAL_OPS | POOL_NAMES | %i[GETCONST GETMCNST]).include?(src.op)
    end
  end

  # The Array literal +src+ at +at+ builds; +frozen+ when nothing can change it before it is read.
  def array_table(irep, program, at, src, index, frozen:)
    first, count = src.typed.size == 3 ? [src.typed[1].value, src.typed[2].value] : [src.reg, src.typed[1].value]
    values = (0...count.to_i).map { |k| built(irep, program, at, first.to_i + k, index) }
    return nil unless values.all?
    Set[Table.new(:array, Set.new, values.reduce(Set.new, :|), frozen)]
  end

  # Whether the fresh Array an ARRAY at +from+ leaves in +reg+ reaches the read at +to+ unseen: straight-line loads in
  # between, none of which names +reg+, so nothing else holds the Array to change it (`[:a, :b][i]`).
  def unaliased?(program, from, to, reg)
    targets = StaticDispatchSymbolUses.jump_targets(program)
    ((from + 1)..to).none? { |k| targets.include?(k) } &&
      ((from + 1)...to).all? do |k|
        src = program.source_at(k)
        PLAIN_LOADS.include?(src.op) && !src.regs.include?(reg)
      end
  end

  # Ops that read only the registers they name and write only their first.
  PLAIN_LOADS = (StaticDispatchSymbolUses::LITERAL_OPS | POOL_NAMES |
                 %i[MOVE GETUPVAR GETIV GETGV GETCV GETCONST GETMCNST BLOCK]).freeze

  # RETURN_NODES: what a call of +name+ answers when every Ruby body of the name returns a literal or a table read, and
  # nothing else can answer it: no native or alias spells it, no Symbol names it (an attr_reader, a define_method), and
  # no method_missing stands in for a missing one.
  def returned(name, argc, index)
    cache = index[:return_cache]
    return cache[name] if cache.key?(name)

    cache[name] = nil # recursion is unknown
    bodies = index[:bodies_of][name]
    cache[name] = if name.match?(IDENTIFIER) && !bodies.empty? && !index[:outside].include?(name) &&
                     !index[:aliased].include?(name) && !index[:symbols].include?(name) && !index[:method_missing]
                    bodies.each_with_object(Set.new) do |body, out|
                      return cache[name] = nil unless returns_into(body, index, out)
                    end
                  end
  end

  def returns_into(body, index, out)
    return false if index[:block_returns].include?(body)

    program = BytecodeIR.for(body)
    program.instructions.all? do |ins|
      next true unless ins.source.op == :RETURN

      nodes = nodes_at(body, program, ins.index, ins.source.reg.to_i, index)
      nodes ? out.merge(nodes) : false
    end
  end
end
