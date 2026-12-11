#!/usr/bin/env ruby
# frozen_string_literal: true

# CORE_ENUMERATOR_FREE (tools/bc2cpp/core_enumerator_free.rb): the proof that no Enumerator is made in the closed build,
# which releases the methods of mruby-enumerator's Fiber machinery. Each fixture is a small world: a core file at
# mruby-enumerator's path (the released methods), one at array.rb's (the iterators that make an Enumerator), an optional
# native, and the engine's Ruby.
#
#   creators
#     - `return to_enum(:each) unless block_given?`, `unless blk`, and the short circuit `args.size == 1 && !blk` make an
#       Enumerator only without a block (:blockless); `Enumerator.new` after a block test (chunk) and a `zip` that wraps its
#       arguments make one for any call (:always); a method that forwards its block, an alias, and a native `to_enum` call
#       (with the no-argument test the C text states) are creators of their own name;
#     - the methods of Enumerator, Generator and Yielder are not creators: they run on an existing instance;
#   sites and receivers (both directions)
#     - a block (literal, Symbol, or the caller's own where it is given) is no site to prove; an argument to a no-argument
#       native is none either;
#     - a blockless site is proven by the receiver: an engine class that defines the name itself, `new` of one, an ivar, a
#       parameter, an attr_accessor, a self send; and refused for a literal Array, an Enumerable includer, an untyped call
#       result, an element, a parameter some caller gives an Array;
#   other ways in: an engine `to_enum` or Enumerator constant, a Symbol that names a creator and reaches a lookup, a native
#     that spells a creator name, a `method_missing`.
#   CORE_FIBER_FREE: a Fiber constant only where no code runs it (Enumerator#next while no Enumerator is made, or left out),
#     refuted by an engine Fiber, a const_get, a native that spells Fiber or const_get.
#
# Usage: MRBC=path/to/mrbc ruby scripts/bc2cpp/core_enumerator_free_check.rb

require_relative '../../tools/bc2cpp/world_root'
require 'set'
require 'tmpdir'
require 'fileutils'
require_relative 'check_support'
require_relative '../../tools/bc2cpp/static_dispatch_registrations'
require_relative '../../tools/bc2cpp/legacy_cpp'

suite = FixtureCheck.new('core_enumerator_free_check')
suite.require_mrbc!
EF = CoreEnumeratorFree

# The released file: Enumerator and friends, Kernel#to_enum, Enumerable#zip/#chunk.
ENUMERATOR_RB = <<~'RUBY'
  class Enumerator
    def initialize(obj, meth = :each, *args, &block)
      @obj = obj
      @meth = meth
    end

    def each(&block)
      @obj.__send__(@meth, &block)
    end

    def with_index(offset = 0, &block)
      return to_enum(:with_index, offset) unless block
      each { |x| block.call(x, offset) }
    end

    class Generator
      def initialize(&block); @b = block; end
      def each(&block); Yielder.new(&block); end
    end

    class Yielder
      def initialize(&block); @b = block; end
      def yield(x); @b.call(x); end
    end
  end

  module Kernel
    def to_enum(meth = :each, *args)
      Enumerator.new self, meth, *args
    end
    alias enum_for to_enum
  end

  module Enumerable
    def zip(*args, &block)
      args = args.map { |a| a.to_enum(:each) }
      args
    end

    def chunk(&block)
      return to_enum(:chunk) unless block
      Enumerator.new { |y| y.yield 1 }
    end
  end
RUBY

# The iterators: every shape of guard, an alias, a forwarder, a block-less-only creator and one that never makes one.
ARRAY_RB = <<~'RUBY'
  module Enumerable
    def each_pair_of(&block)
      return to_enum(:each_pair_of) unless block_given?
      each(&block)
    end

    def keep(&blk)
      return to_enum(:keep) unless blk
      each(&blk)
    end

    def sub_all(*args, &blk)
      return to_enum(:sub_all, *args) if args.size == 1 && !blk
      args
    end

    def collect(&block)
      return to_enum(:collect) unless block
      each(&block)
    end
    alias map collect

    def peek_all
      each { |x| x }
    end
  end

  class Array
    include Enumerable

    def each(&block)
      return to_enum(:each) unless block_given?
      i = 0
      while i < size
        block.call(self[i])
        i += 1
      end
      self
    end

    def reverse_each(&block)
      each(&block)
    end
  end

  module Kernel
    def loop
      return to_enum(:loop) unless block_given?
      yield
    end
  end
RUBY

# array.c's shape: Array#index answers an Enumerator only without an argument and without a block.
INDEX_C = <<~'C'
  static mrb_value
  fx_ary_index(mrb_state *mrb, mrb_value self)
  {
    mrb_value obj, blk;

    if (mrb_get_args(mrb, "|o&", &obj, &blk) == 0 && mrb_nil_p(blk)) {
      return mrb_funcall_id(mrb, self, MRB_SYM(to_enum), 1, mrb_symbol_value(MRB_SYM(index)));
    }
    return mrb_nil_value();
  }

  #define MRB_MT_CLASS Array
  static const mrb_mt_entry array_rom_entries[] = {
    MRB_MT_ENTRY(fx_ary_index, MRB_SYM(index), MRB_ARGS_OPT(1))
  };
  #undef MRB_MT_CLASS

  void
  mrb_init_array(mrb_state *mrb)
  {
    struct RClass *a;

    mrb->array_class = a = mrb_define_class_id(mrb, MRB_SYM(Array), mrb->object_class);
    MRB_MT_INIT_ROM(mrb, a, array_rom_entries);
  }
C

# Compiles a world: +core+ maps a path below the world's root to its source (added to the two fixed core files), +engine+ is
# one source. The block gets the compiled pieces while the files exist.
def with_world(suite, engine:, core: {}, native: nil, native_name: 'native.c')
  Dir.mktmpdir('core_enumerator_free_fixture') do |root|
    compile = lambda do |rel, source, label|
      path = File.join(root, rel)
      FileUtils.mkdir_p(File.dirname(path))
      File.write(path, source)
      ireps, top = compile_ireps([path], label, root, mrbc: suite.mrbc)
      { ireps: ireps, tuple: build_registry(ireps, top), path: path }
    end
    core_files = ({ 'mruby-enumerator/mrblib/enumerator.rb' => ENUMERATOR_RB, 'mruby/mrblib/array.rb' => ARRAY_RB }.merge(core))
                 .each_with_index.map { |(rel, source), i| compile.call(rel, source, "core#{i}") }
    native_paths = []
    entries = []
    if native
      path = File.join(root, native_name)
      FileUtils.mkdir_p(File.dirname(path))
      File.write(path, native)
      native_paths << path
      entries.concat(CoreNativeCandidates.entries([path]))
    end
    yield(engine: compile.call('engine/main.rb', engine, 'engine'), core: core_files, native: native_paths, entries: entries)
  end
end

def inputs_of(world, symbol_names = nil, block_returns: {})
  sdr = StaticDispatchRegistrations
  lookups = StaticDispatchSymbolUses.lookups(world[:engine][:ireps])
  EF.inputs(engine: world[:engine], core: world[:core], native: world[:native], entries: world[:entries],
            map: NativeOwnerMap.build([]), symbol_lookups: symbol_names || lookups, strip: sdr.method(:strip_c_comments),
            tokens: ->(text, found) { sdr.native_name_tokens(text, found, []) }, entry_name: CoreNativeCandidates::ENTRY_NAME,
            implicit_names: IMPLICIT_DISPATCH_NAMES.values, block_returns: block_returns)
end

# The proof of a world.
def prove(suite, engine:, core: {}, native: nil, block_returns: {})
  with_world(suite, engine: engine, core: core, native: native) { |world| EF.prove(inputs_of(world, block_returns: block_returns)) }
end

def creators(result)
  result.creators.to_h { |c| ["#{c.owner}##{c.name}", c.mode] }
end

def unproven_for(result, name)
  result.unproven.select { |u| u.name == name }
end

# --- creators ---------------------------------------------------------------------------------------------------------
base = prove(suite, engine: "class Quiet\nend\n", native: INDEX_C)
found = creators(base)
suite.check("a bare `unless block_given?` guard makes a blockless creator (#{found['Enumerable#each_pair_of']})",
            found['Enumerable#each_pair_of'] == :blockless && found['Array#each'] == :blockless && found['Kernel#loop'] == :blockless)
suite.check('`unless blk` on the block parameter does too', found['Enumerable#keep'] == :blockless)
suite.check('so does a short circuit `args.size == 1 && !blk` (the jump on the second test has one feasible edge)',
            found['Enumerable#sub_all'] == :blockless)
suite.check('an alias copies the creator (`alias map collect`)', found['Enumerable#map'] == :blockless)
suite.check('a method that passes its own block on makes an Enumerator without one', found['Array#reverse_each'] == :blockless)
suite.check('Enumerator.new after the block test (chunk) and a zip that wraps its arguments make one for any call',
            found['Enumerable#chunk'] == :always && found['Enumerable#zip'] == :always && found['Kernel#to_enum'] == :always)
suite.check('the methods of Enumerator, Generator and Yielder are not creators (they need an instance)',
            found.none? { |k, _| k.start_with?('Enumerator#', 'Enumerator::Generator#', 'Enumerator::Yielder#') })
suite.check('a native to_enum call is a creator of its name, without an argument (array.c)',
            base.creators.any? { |c| c.owner == 'Array' && c.name == 'index' && c.noarg })
suite.check('an iterator that makes none (peek_all) is no creator', !found.key?('Enumerable#peek_all'))

# --- the engine holds ---------------------------------------------------------------------------------------------------
engine_ok = <<~'RUBY'
  class Route
    attr_accessor :index

    def initialize
      @index = 0
    end

    def each
      @index
    end

    def step(count)
      @index += count
    end
  end

  class Holder
    def initialize(route)
      @route = route
    end

    def current
      @route.index
    end

    def walk
      @route.each
    end
  end

  class Game
    def initialize
      @route = Route.new
      @holder = Holder.new(@route)
    end

    def run
      @route.index
      @holder.walk
      [1, 2, 3].each { |x| x }
      [4].map { |x| x + 1 }
      [5].reverse_each { |x| x }
      [6, 7].index(6)
      loop { break }
      route = Route.new
      go(route)
    end

    def go(r)
      r.each
      r.index
    end

    def captured
      held = Route.new
      [1].each { held.index }
      held.each
    end

    def rescued
      yield
    rescue StandardError => e
      e.each
    end

    def counted(n)
      total = n + 1
      total.index
    end
  end

  class Cell < Route
    def each
      super
    end
  end
RUBY
ok = prove(suite, engine: engine_ok, native: INDEX_C)
suite.check("blocks, an argument to Array#index, and receivers that are engine classes defining the name hold (#{ok.unproven.map(&:why).first(2).inspect})",
            ok.holds)
suite.check('the receiver-proven sites are counted', ok.proven[:receiver].to_i >= 4 && ok.proven[:given].to_i >= 4)

# --- the engine does not hold -------------------------------------------------------------------------------------------
cases = {
  'a literal Array receiver' => ["class A\n  def run\n    [1].each\n  end\nend\n", 'each'],
  'an Array in a parameter' => ["class A\n  def run\n    take([1])\n  end\n\n  def take(x)\n    x.each\n  end\nend\n", 'each'],
  'an untyped call result' => ["class A\n  def run(box)\n    box.items.map\n  end\nend\n", 'map'],
  'an element read' => ["class A\n  def run(list)\n    list[0].each\n  end\nend\n", 'each'],
  'an Enumerable includer' => ["class Bag\n  include Enumerable\n  def each\n    yield 1\n  end\nend\n\nclass A\n  def run\n    Bag.new.map\n  end\nend\n", 'map'],
  'a blockless Array#index' => ["class A\n  def run\n    [1].index\n  end\nend\n", 'index'],
  'a zip, with or without a block' => ["class A\n  def run(a)\n    a.zip([1]) { |p| p }\n  end\nend\n", 'zip'],
  'a blockless loop' => ["class A\n  def run\n    loop\n  end\nend\n", 'loop'],
  'a subclass of Array' => ["class Stack < Array\nend\n\nclass A\n  def run\n    Stack.new.each\n  end\nend\n", 'each'],
  'a parameter that gets an Array from one caller' => ["class Route\n  def each\n    1\n  end\nend\n\nclass A\n  def run\n    take(Route.new)\n    take([1])\n  end\n\n  def take(x)\n    x.each\n  end\nend\n", 'each'],
  'an ivar that holds an Array in another method' => ["class A\n  def initialize\n    @items = Object.new\n  end\n\n  def run\n    @items = [1]\n    @items.each\n  end\nend\n", 'each'],
  'a block that is nil' => ["class A\n  def run(a)\n    a.each(&nil)\n  end\nend\n", 'each']
}
# A method nobody calls has no argument at all; the driver hands every `run` something the model cannot type.
DRIVER = "\nA.new.run($stdin)\n"
cases.each do |label, (source, name)|
  result = prove(suite, engine: source + DRIVER, native: INDEX_C)
  suite.check("#{label} is unproven (#{unproven_for(result, name).map(&:why).first.to_s[0, 60]})",
              !result.holds && unproven_for(result, name).any? { |u| u.line.to_i.positive? })
end

forwarder = <<~'RUBY'
  class Wrapper
    def initialize(items)
      @items = items
    end

    def each(&block)
      @items.each(&block)
    end
  end

  class A
    def run
      Wrapper.new([1]).each
    end
  end
RUBY
result = prove(suite, engine: forwarder + DRIVER, native: INDEX_C)
suite.check('an engine method that forwards a nil block is a creator, and its blockless caller is unproven',
            creators(result)['Wrapper#each'] == :blockless && !result.holds && unproven_for(result, 'each').any?)
result = prove(suite, engine: forwarder.sub('Wrapper.new([1]).each', 'Wrapper.new([1]).each { |x| x }') + DRIVER, native: INDEX_C)
suite.check('the same caller with a block holds', result.holds)

direct = prove(suite, engine: "class A\n  def run(x)\n    x.to_enum(:each) { |y| y }\n    Enumerator.new { |y| y }\n  end\nend\n")
suite.check('an engine to_enum or Enumerator constant is a way in',
            !direct.holds && direct.unproven.any? { |u| u.why == 'an engine method calls to_enum' && u.where == 'A#run' && u.line.to_i.positive? })

symbol = prove(suite, engine: "class A\n  def run(list)\n    list.map(&:each)\n  end\nend\n")
suite.check('a Symbol naming a creator that reaches a lookup is unproven (map(&:each) calls each with no block)',
            !symbol.holds && symbol.unproven.any? { |u| u.why.include?('Symbol :each') })
suite.check('a lookup that takes a computed name refuses the proof',
            !prove(suite, engine: "class A\n  def run(o, n)\n    o.send(n)\n  end\nend\n").holds)

missing = prove(suite, engine: "class A\n  def method_missing(n, *a)\n    nil\n  end\nend\n")
suite.check('a method_missing refuses the proof', !missing.holds && missing.unproven.any? { |u| u.name == 'method_missing' })

native_spells = prove(suite, engine: "class Quiet\nend\n", native: INDEX_C + "static const char *probe = \"each\";\n")
suite.check('native text that spells a creator name refuses the proof',
            !native_spells.holds && native_spells.unproven.any? { |u| u.why.include?('native text spells the creator name each') })
suite.check('the native creator\'s own to_enum call is not a spelling', base.holds)

# --- a native send of a creator name that passes a block the native builds (enum.c's inject and entries) ----------------
# The native's own `each` send with a cfunc proc it made itself never creates an Enumerator; the spelling is a send with a
# literal block. A send whose block the native did not build, or built on some path only, or sent without a block, stays
# a spelling.
def each_native(body)
  <<~C
    static mrb_value
    nat_each_i(mrb_state *mrb, mrb_value self)
    {
      return mrb_nil_value();
    }

    static mrb_value
    nat_entries(mrb_state *mrb, mrb_value self)
    {
      mrb_value ary = mrb_ary_new(mrb);
    #{body}
      return ary;
    }
  C
end
SEND_EACH = 'mrb_funcall_with_block(mrb, self, MRB_SYM(each), 0, NULL, mrb_obj_value(%s));'
own_block = "    struct RProc *blk = mrb_proc_new_cfunc_with_env(mrb, nat_each_i, 1, &ary);\n    #{format(SEND_EACH, 'blk')}"
split = "    struct RProc *p;\n    p = mrb_proc_new_cfunc_with_env(mrb, nat_each_i, 1, &ary);\n    #{format(SEND_EACH, 'p')}"
inner = "    if (mrb_test(self)) {\n      struct RProc *blk = mrb_proc_new_cfunc_with_env(mrb, nat_each_i, 1, &ary);\n      #{format(SEND_EACH, 'blk')}\n    }"
native_each = {
  'a block the native builds before the send (enum.c entries)' => [own_block, true],
  'an assignment split from its declaration (enum.c inject)' => [split, true],
  'the send and the block in one inner block' => [inner, true],
  'a block the caller gives (mrb_get_args "&")' => ["    mrb_value blk = mrb_nil_value();\n    mrb_get_args(mrb, \"&\", &blk);\n    #{format(SEND_EACH, 'blk')}", false],
  'a block that is NULL' => ["    struct RProc *blk = NULL;\n    #{format(SEND_EACH, 'blk')}", false],
  'a block assigned again after it is built' => ["#{own_block}\n    blk = NULL;", false],
  'a block built on one path only' => ["    struct RProc *blk;\n    if (mrb_test(self)) {\n      blk = mrb_proc_new_cfunc_with_env(mrb, nat_each_i, 1, &ary);\n    }\n    #{format(SEND_EACH, 'blk')}", false],
  'a send without a block (mrb_funcall_id)' => ['    mrb_funcall_id(mrb, self, MRB_SYM(each), 0, NULL);', false],
  'a spelling in a string' => ['    mrb_funcall(mrb, self, "each", 0);', false],
  'a block built by the native but passed as nil' => ["    mrb_funcall_with_block(mrb, self, MRB_SYM(each), 0, NULL, mrb_nil_value());", false]
}
native_each.each do |label, (body, accepted)|
  result = prove(suite, engine: "class Quiet\nend\n", native: INDEX_C + each_native(body))
  spelled = result.unproven.any? { |u| u.name == 'each' && u.file.to_s.end_with?('native.c') }
  suite.check("native `each` with #{label} is #{accepted ? 'settled by its block' : 'unproven'}",
              accepted ? result.holds : (!result.holds && spelled))
end

always_each = prove(suite, engine: "class Odd\n  def each\n    to_enum(:each)\n  end\nend\n", native: INDEX_C + each_native(own_block))
suite.check('a native block send of a name that makes an Enumerator for any call is unproven',
            !always_each.holds && always_each.unproven.any? { |u| u.name == 'each' && u.file.to_s.end_with?('native.c') && u.why.include?('any call') })

# --- a call with a block whose result is the block's value -------------------------------------------------------------
timed = <<~'RUBY'
  class Route
    def each
      1
    end
  end

  module Timed
    def self.measure(label)
      yield
    end
  end

  class A
    def run
      Timed.measure('route') { Route.new }.each
    end
  end
RUBY
declared = { 'measure' => [BlockReturns::Entry.new(owner: 'Timed.singleton', name: 'measure', kind: :block_value, args: 1, arity: 0, native: false)] }
suite.check('a checked block-value declaration types the call by its block (Timed.measure { Route.new }.each)',
            prove(suite, engine: timed + DRIVER, native: INDEX_C, block_returns: declared).holds)
suite.check('without the declaration the call may return anything',
            !prove(suite, engine: timed + DRIVER, native: INDEX_C).holds)
suite.check('and the block\'s own value counts (a block that ends in an Array)',
            !prove(suite, engine: timed.sub('{ Route.new }.each', '{ [1] }.each') + DRIVER, native: INDEX_C,
                                                    block_returns: declared).holds)

# --- CORE_FIBER_FREE (core_fiber_free.rb), which builds on this proof -------------------------------------------------
fiber_free = lambda do |engine:, core: {}, native: INDEX_C, left_out: Set.new, native_name: 'native.c', defining: nil,
                        context_setters: []|
  with_world(suite, engine: engine, core: core, native: native, native_name: native_name) do |w|
    inputs = inputs_of(w)
    enumerators = EF.prove(inputs)
    CoreFiberFree.prove(inputs, enumerator_free: -> { enumerators.holds }, left_out: left_out, defining: defining,
                                context_setters: context_setters)
  end
end
# Enumerator#next's shape: the one Fiber.new of mruby's Ruby.
fiber_next = { 'mruby-enumerator/mrblib/enumerator.rb' => ENUMERATOR_RB.sub("class Enumerator\n", <<~'RUBY') }
  class Enumerator
    def next
      @fib ||= Fiber.new { Fiber.yield 1 }
      @fib.resume
    end
RUBY
failing = cases.fetch('a literal Array receiver').first + DRIVER
suite.check('no Fiber constant, no native that spells one: no Fiber is made', fiber_free.call(engine: engine_ok).holds)
suite.check('a Fiber.new in the engine refutes it', !fiber_free.call(engine: "class A\n  def run\n    Fiber.new { 1 }.resume\n  end\nend\n").holds)
suite.check('Enumerator#next names Fiber: fine while no Enumerator is made',
            fiber_free.call(engine: engine_ok, core: fiber_next).holds)
suite.check('not when one may be', !fiber_free.call(engine: failing, core: fiber_next).holds)
suite.check('unless the build leaves Enumerator#next out (nothing calls it)',
            fiber_free.call(engine: failing, core: fiber_next, left_out: Set['Enumerator#next']).holds)
suite.check('a const_get refutes it (the name may be computed)',
            !fiber_free.call(engine: "class A\n  def run(n)\n    Object.const_get(n)\n  end\nend\n").holds)
fiber_c = ->(body) { "#{INDEX_C}\nstatic mrb_value fx_make(mrb_state *mrb, mrb_value self)\n{\n  #{body}\n}\n" }
suite.check('a native that names the class refutes it',
            !fiber_free.call(engine: engine_ok, native: fiber_c.call('return mrb_obj_value(mrb_class_get(mrb, "Fiber"));')).holds)
suite.check('so does one that calls const_get',
            !fiber_free.call(engine: engine_ok, native: fiber_c.call('return mrb_funcall(mrb, self, "const_get", 1, self);')).holds)
# LISTS_WORLD (a world that links mruby-fiber, wio): fiber.c's own spelling is the class's definition, which makes no Fiber
# while no other native calls its C constructor (StaticDispatchRegistrations.fiber_c_makers).
fiber_src = 'mrbgems/mruby-fiber/src/fiber.c'
defines = fiber_c.call('return mrb_obj_value(mrb_define_class(mrb, "Fiber", mrb->object_class));')
suite.check('fiber.c defining the class does not refute it while no native calls mrb_fiber_new',
            fiber_free.call(engine: engine_ok, native: defines, native_name: fiber_src, defining: -> { true }).holds)
suite.check('it does when one may',
            !fiber_free.call(engine: engine_ok, native: defines, native_name: fiber_src, defining: -> { false }).holds)
suite.check('and any other native naming the class still does',
            !fiber_free.call(engine: engine_ok, native: defines, defining: -> { true }).holds)
Dir.mktmpdir('fiber_c_makers') do |dir|
  write = ->(rel, text) { File.join(dir, rel).tap { |p| FileUtils.mkdir_p(File.dirname(p)) && File.write(p, text) } }
  own = write.call(fiber_src, "MRB_API mrb_value\nmrb_fiber_new(mrb_state *mrb, const struct RProc *p) { return fiber_new(p); }\n")
  decl = write.call('include/mruby.h', "MRB_API mrb_value mrb_fiber_new(mrb_state *mrb, const struct RProc *proc);\n")
  call = write.call('src/host.c', "void h(mrb_state *mrb) { mrb_fiber_new(mrb, p); }\n")
  sdr = StaticDispatchRegistrations
  suite.check("fiber.c's definition and mruby.h's declaration call no mrb_fiber_new", sdr.fiber_c_makers([own, decl]).empty?)
  suite.check('another native that calls it does', sdr.fiber_c_makers([own, decl, call]) == [call])
end
# ROOT_CONTEXT_ONLY: the proof also says the context is always the root one, so a native that switches it refutes it.
suite.check('a native that sets the state\'s context refutes it',
            !fiber_free.call(engine: engine_ok, context_setters: ['mrbgems/mruby-task/src/task.c']).holds)
Dir.mktmpdir('context_setters') do |dir|
  write = ->(rel, text) { File.join(dir, rel).tap { |p| FileUtils.mkdir_p(File.dirname(p)) && File.write(p, text) } }
  own = [write.call('3rd/mruby/src/state.c', "static void i(mrb_state *mrb) { mrb->c = mrb_malloc(mrb, 1); }\n"),
         write.call('3rd/mruby/src/vm.c', "static void t(mrb_state *mrb, struct mrb_context *c) { mrb->c = c->prev; }\n"),
         write.call('3rd/mruby/src/error.c', "void a(mrb_state *mrb) { struct mrb_context *c = mrb->c = mrb->root_c; }\n"),
         write.call(fiber_src, "static void s(mrb_state *mrb, struct mrb_context *c) { mrb->c = c; }\n")]
  task = write.call('mrbgems/mruby-task/src/task.c', "static void s(mrb_state *mrb, struct t *t) { mrb->c = &t->c; }\n")
  named = write.call('src/host.c', "void h(mrb_state *st, struct mrb_context *x) { st->c = x; }\n")
  reads = write.call('src/reads.c', "void k(mrb_state *mrb, mrb_value o, struct RClass *c) {\n" \
                                    "  mrb_obj_ptr(o)->c = c;\n  if (mrb->c == mrb->root_c) mrb->c->status = 0;\n}\n")
  comment = write.call('src/doc.c', "/* mrb->c = other; */\nint x;\n")
  setters = ->(files) { CoreFiberFree.context_setters(files, StaticDispatchRegistrations.method(:strip_c_comments)) }
  suite.check("mruby's own context code (state.c, vm.c, error.c) and fiber.c set no other context", setters.call(own).empty?)
  suite.check('a task switch does, and so does a state under another name', setters.call(own + [task, named]) == [task, named])
  suite.check("a class pointer, a comparison and a comment are no context set", setters.call([reads, comment]).empty?)
end
suite.check("value.h's type-name table does not",
            fiber_free.call(engine: engine_ok, native: fiber_c.call("return self;\n}\n#define T(f) f(MRB_TT_FIBER,       struct RFiber,      \"Fiber\")\nstatic void fx_x(void) {")).holds)

# --- the hook into the closed-list proof ---------------------------------------------------------------------------------
reasons = {
  'Enumerator#each' => "#{CoreMethods::ENUMERATOR_REASON} (Fiber machinery)",
  'Kernel#to_enum' => "#{CoreMethods::ENUMERATOR_REASON} (Fiber machinery)",
  'Enumerable#zip' => "#{CoreMethods::ENUMERATOR_REASON} (Fiber machinery)",
  'Enumerator::Yielder#<<' => "#{CoreMethods::ENUMERATOR_REASON} (Fiber machinery)",
  'Hash#to_proc' => 'builds a lambda'
}
sdr = StaticDispatchRegistrations
released = ->(engine) do
  with_world(suite, engine: engine, native: INDEX_C) do |w|
    sdr.enumerator_free_keys(reasons, w[:core], w[:engine][:ireps], w[:native], w[:entries], NativeOwnerMap.build([]), w[:engine][:tuple],
                             StaticDispatchSymbolUses.lookups(w[:engine][:ireps]), BC2CPP_WORLD_ROOT)
  end
end
suite.check("a holding proof lists the methods of the group (an operator too), and the alias of to_enum (#{released.call(engine_ok).sort.join(', ')})",
            released.call(engine_ok).sort == %w[Enumerable#zip Enumerator#each Enumerator::Yielder#<< Kernel#enum_for Kernel#to_enum])
suite.check('a failing one lists none, and keeps the result for the report',
            released.call(cases.fetch('a literal Array receiver').first + DRIVER).empty? && !sdr.enumerator_free.holds)

suite.finish!
