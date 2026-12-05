#!/usr/bin/env ruby
# frozen_string_literal: true

# Unit checks for RESPOND_TO_NAMES (tools/bc2cpp/static_dispatch_respond_to_names.rb): the names a respond_to? can be
# asked about, through literal arguments and forwarding methods, and every shape that must leave the set unknown.
#
# Usage: MRBC=path/to/host/mrbc ruby scripts/bc2cpp/respond_to_names_check.rb

require 'set'
require 'tmpdir'
require_relative 'check_support'
require_relative '../../tools/bc2cpp/irep'
require_relative '../../tools/bc2cpp/static_dispatch_respond_to_names'

suite = FixtureCheck.new('respond_to_names_check')
suite.require_mrbc!
check = suite.method(:check)

# The names for source (nil when unproven), with the method name of each body irep from its definition.
def names_of(suite, source, owner: nil, **opts)
  suite.compile(source) do |ireps, _root, _dir|
    name_of = {}
    ireps.each_value do |irep|
      irep.instructions.each do |insn|
        next unless %i[SDEF TDEF METHOD DEF].include?(insn.op)

        target = insn.typed.find { |o| o.kind == :irep }
        name_of[irep.reps[target.value]] = insn.sym if target && insn.sym && irep.reps[target.value]
      end
    end
    group = { ireps: ireps, name_of: name_of }
    group[:owner_of] = name_of.transform_values { owner } if owner
    StaticDispatchRespondToNames.names([group], lookups: StaticDispatchSymbolUses.lookups(ireps), **opts)
  end
end

FORWARDER = <<~'RUBY'
  module Rec
    def self.field?(obj, name)
      obj.respond_to?(name)
    end

    def self.state(obj, name)
      field?(obj, name) ? 1 : 0
    end
  end

  def run(x)
    x.respond_to?(:each)
    x.respond_to?("size")
    Rec.field?(x, :system)
    Rec.state(x, :hp)
  end
RUBY

found = names_of(suite, FORWARDER)
check.call('literal arguments and forwarded literals are the set', found == Set['each', 'size', 'system', 'hp'])

check.call('a forwarder passed a computed name is unproven',
           names_of(suite, FORWARDER + "def more(x, y); Rec.field?(x, y.to_sym); end\n").nil?)
check.call('a forwarder named by a Symbol literal is unproven',
           names_of(suite, FORWARDER + "def more(x); Rec.send(:field?, x, :a); end\n").nil?)
check.call('an aliased forwarder is unproven',
           names_of(suite, FORWARDER + "module Rec; class << self; alias other field?; end; end\n").nil?)
check.call('an alias_method of a forwarder is unproven',
           names_of(suite, FORWARDER + "module Rec; class << self; alias_method :other, :field?; end; end\n").nil?)
check.call('a forwarder named by a block Symbol is unproven',
           names_of(suite, FORWARDER + "def more(a); a.each_with_index(&:state); end\n").nil?)
check.call('a hash key spelling a forwarder is no lookup',
           names_of(suite, FORWARDER + "def more; { field?: 1, state: 2 }; end\n") == Set['each', 'size', 'system', 'hp'])
check.call('a splat call of a forwarder is unproven',
           names_of(suite, FORWARDER + "def more(x, a); Rec.field?(*a); end\n").nil?)
check.call('a query of a computed name is unproven', names_of(suite, "def q(x, y); x.respond_to?(y.name); end\n").nil?)
check.call('a query from a block parameter is unproven',
           names_of(suite, "def q(x, a); a.each { |m| x.respond_to?(m) }; end\n").nil?)
check.call('respond_to? named by a Symbol is unproven', names_of(suite, "def q(x); x.send(:respond_to?, :a); end\n").nil?)
check.call('a Ruby respond_to? is unproven', names_of(suite, "class A; def respond_to?(n, p = false); super; end; end\n").nil?)

# Tables: frozen literal constants, read by index or iterated (static_dispatch_respond_to_names.rb's Table).
TABLES = <<~'RUBY'
  module T
    FIELD = { boat: :boat_name, ship: :ship_name }.freeze
    ROWS = [%i[a_key a_term].freeze, %i[b_key b_term].freeze].freeze
    PAIRS = { 1 => %i[p_key p_term].freeze }.freeze
    LIST = %i[l_one l_two].freeze
  end

  def run(x, type, id)
    x.respond_to?(T::FIELD[type])
    T::ROWS.each_with_index { |(key, term), i| x.respond_to?(term) }
    key, term = T::PAIRS[id]
    x.respond_to?(term)
    T::LIST.reduce(0) { |s, f| s + (x.respond_to?(f) ? 1 : 0) }
    x.respond_to?(%i[f_one f_two][type])
  end
RUBY
table_names = Set['boat_name', 'ship_name', 'a_key', 'a_term', 'b_key', 'b_term', 'p_key', 'p_term', 'l_one', 'l_two',
                  'f_one', 'f_two']
check.call('a frozen table read by index or iterated adds its literals', names_of(suite, TABLES) == table_names)
check.call('an unfrozen table is unproven',
           names_of(suite, "C = { a: :x }\ndef q(o, k); o.respond_to?(C[k]); end\n").nil?)
check.call('an unfrozen row of a frozen table is unproven',
           names_of(suite, "C = [[:a, :b]].freeze\ndef q(o); C.each { |k, t| o.respond_to?(t) }; end\n").nil?)
check.call('a constant assigned twice is unproven',
           names_of(suite, "C = [:a].freeze\nC = [:b, :c].freeze\ndef q(o, i); o.respond_to?(C[i]); end\n").nil?)
check.call('a constant a class shares a name with is unproven',
           names_of(suite, "module M; C = [:a].freeze; end\nclass C; end\ndef q(o, i); o.respond_to?(M::C[i]); end\n").nil?)
check.call('a constant a native spells is unproven', names_of(suite, TABLES, outside: Set['FIELD']).nil?)
check.call('const_set anywhere is unproven', names_of(suite, TABLES + "def m; T.const_set(:X, 1); end\n").nil?)
check.call('a reduce memo is unproven',
           names_of(suite, "C = %i[a].freeze\ndef q(o); C.reduce(:z) { |s, f| o.respond_to?(s) }; end\n").nil?)
check.call('a substring of a table name is unproven',
           names_of(suite, "C = %i[abc].freeze\ndef q(o); o.respond_to?(C[0][1]); end\n").nil?)
check.call('an element of a slice of a table is unproven',
           names_of(suite, "C = %i[a b].freeze\ndef q(o, r); o.respond_to?(C[r][0]); end\n").nil?)
check.call('a mutable String in a table is unproven',
           names_of(suite, "C = ['a'].freeze\ndef q(o, i); o.respond_to?(C[i]); end\n").nil?)
check.call('a literal Array a local holds is unproven',
           names_of(suite, "def q(o, y, i); a = [:a]; a << y; o.respond_to?(a[i]); end\n").nil?)
check.call('a block handed to anything but a core iterator is unproven',
           names_of(suite, "def keep(&b); b; end\ndef q(o); keep { |m| o.respond_to?(m) }.call(:z); end\n").nil?)
check.call('an iterator a Ruby Array method replaces is unproven',
           names_of(suite, TABLES + "class Array; def each; yield :z; end; end\n", owner: 'Array').nil?)
check.call('an iterator a module mixed into a core class replaces is unproven',
           names_of(suite, TABLES + "module Mix; def each; yield :z; end; end\nclass Array; include Mix; end\n",
                    owner: 'Mix').nil?)

RETURNS = "def pick(e); return :r_one if e; :r_two; end\ndef q(o, e); o.respond_to?(pick(e)); end\n"
check.call('a call whose every body returns a literal adds the literals', names_of(suite, RETURNS) == Set['r_one', 'r_two'])
check.call('a call of a method a Symbol names is unproven', names_of(suite, RETURNS + "def m; send(:pick, 1); end\n").nil?)
check.call('a call of a method returning its parameter is unproven',
           names_of(suite, RETURNS + "class Other; def pick(e); e; end; end\n").nil?)
check.call('a call of a method a block returns from is unproven',
           names_of(suite, "def pick(e); e.each { |v| return v }; :r; end\ndef q(o, e); o.respond_to?(pick(e)); end\n").nil?)
check.call('a zero-argument send skips a forwarder of more',
           names_of(suite, FORWARDER + "def more(x); x.state; end\n") == Set['each', 'size', 'system', 'hp'])

optional = "def fwd(x, name = :dflt); x.respond_to?(name); end\ndef run(x); fwd(x); fwd(x, :given); end\n"
check.call('an optional parameter adds its default and its arguments', names_of(suite, optional) == Set['dflt', 'given'])
check.call('a keyword parameter is unproven',
           names_of(suite, "def fwd(x, name:); x.respond_to?(name); end\ndef run(x); fwd(x, name: :a); end\n").nil?)
check.call('a forwarder a native spells is unproven', names_of(suite, FORWARDER, outside: Set['field?']).nil?)

check.call('a generated query of an interned literal adds it',
           names_of(suite, FORWARDER, gens: ["puts_id = mrb_intern_lit(M, \"puts\");\nif (mrb_respond_to(M, err, puts_id)) x;\n" \
                                              "r1 = mrb_bool_value(mrb_respond_to(M, r2, mrb_symbol(r3)));\n"])&.include?('puts'))
check.call('a generated query of another name is unproven',
           names_of(suite, FORWARDER, gens: ["if (mrb_respond_to(M, err, some_sym(M))) x;\n"]).nil?)
Dir.mktmpdir('respond_to_names_check') do |dir|
  native = File.join(dir, 'ext.c')
  File.write(native, "mrb_funcall(mrb, obj, \"respond_to?\", 1, name);\n")
  check.call('a native that calls respond_to? is unproven', names_of(suite, FORWARDER, natives: [native], root: dir).nil?)
end

suite.finish!
