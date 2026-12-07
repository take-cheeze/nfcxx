#!/usr/bin/env ruby
# encoding: UTF-8
# frozen_string_literal: true

# UNSET_NIL (tools/bc2cpp/ivar_unset_nil.rb): in a world where nothing asks whether an ivar is defined, embedded
# mrb_value slots start as nil and every read is the bare field.
#
#   generated code (needs a host mrbc)
#     - an ivar only some paths assign, one read during construction and a synthesized reader read bare, and
#       #initialize stores no undef;
#     - a world naming instance_variables, instance_variable_defined?, `defined?(@x)`, remove_instance_variable or
#       Marshal.dump, a native spelling mrb_iv_foreach, and BC2CPP_UNSET_NIL=0 keep the undef tests.
#   behaviour (needs a full-core libmruby): interpreted and compiled runs print the same for unset reads on every path,
#     a subclass sharing the family struct, attr_reader, ||=, instance_variable_get/set, dup, clone and GC.stress.
#
# Usage: MRBC=path/to/mrbc [BC2CPP_MRUBY_FULL=dir | BC2CPP_FULL_BUILD_DIR=dir] ruby scripts/bc2cpp/unset_nil_check.rb

require 'tmpdir'
require_relative 'fixture_runtime'

suite = Bc2cppStepCheck.new('bc2cpp unset nil check')

SRC = <<~'RUBY'
  class UnBase
    attr_reader :late
    def initialize(a)
      @seen = [@late, @maybe]
      @maybe = a if a > 0
      @list = []
    end
    def pair; [@maybe, @late, @seen]; end
    def set_late(v); @late = v; self; end
    def memo; @memo ||= @list.size + 10; end
  end
  class UnLeft < UnBase
    def initialize(a)
      super
      @left = a * 2 if a.odd?
    end
    def triple; [@maybe, @left, @late, @extra]; end
    def set_extra(v); @extra = v; self; end
  end
RUBY

OWNERS = %w[UnBase UnLeft].freeze

def code_of(code, name)
  code.scan(/^(?:static )?mrb_value #{name}_impl\w*\(mrb_state\* M.*?(?=^(?:static )?mrb_value \w+\(mrb_state\* M|\z)/m).join
end

def checked?(code, ivar)
  code.include?("mrb_undef_p(((UnBase_ivars*)DATA_PTR(self))->ivar_#{ivar})")
end

def variant(src: SRC, env: {}, native: [])
  saved = env.keys.to_h { |k| [k, ENV.fetch(k, nil)] }
  env.each { |k, v| ENV[k] = v }
  Dir.mktmpdir { |dir| Bc2cppFixtureRuntime.generate(src, dir, core: true, only_owners: OWNERS, native: native).first }
ensure
  saved&.each { |k, v| v.nil? ? ENV.delete(k) : ENV[k] = v }
end

ENV['BC2CPP_SLOT_ASSURED_REPORT'] = '1'
code = suite.generate(SRC, OWNERS)
ENV.delete('BC2CPP_SLOT_ASSURED_REPORT')
puts suite.instance_variable_get(:@err).to_s.lines.grep(/unset-nil/).map { |line| "    #{line}" }.join
pair = code_of(code, 'UnBase_pair')
suite.check('an ivar assigned on one path, or only after construction, reads bare',
            !checked?(pair, 'maybe') && !checked?(pair, 'late') && pair.include?('->ivar_maybe;'))
suite.check('a read during construction and the subclass reads are bare',
            !checked?(code_of(code, 'UnBase_initialize'), 'late') && !checked?(code_of(code, 'UnLeft_triple'), 'left'))
suite.check('no read anywhere keeps the undef test', !code.include?('mrb_undef_p(((UnBase_ivars*)'))
suite.check('#initialize stores nil only where a zeroed mrb_value is not nil',
            code.include?('if (!BC2CPP_NIL_ZEROED) {') && !code_of(code, 'UnBase_initialize').include?('mrb_undef_value()'))

kept = lambda do |what, out|
  suite.check(what, checked?(code_of(out, 'UnBase_pair'), 'maybe') && code_of(out, 'UnBase_initialize').include?('mrb_undef_value()'))
end
kept.call('BC2CPP_UNSET_NIL=0 keeps the tests', variant(env: { 'BC2CPP_UNSET_NIL' => '0' }))
kept.call('a world naming instance_variables keeps the tests', variant(src: "#{SRC}$un_x.instance_variables if $un_never\n"))
kept.call('a world naming instance_variable_defined? keeps the tests',
          variant(src: "#{SRC}$un_x.instance_variable_defined?(:@maybe) if $un_never\n"))
kept.call('a world with defined?(@x) keeps the tests',
          variant(src: SRC.sub('def memo;', 'def dfn; defined?(@maybe); end; def memo;')))
kept.call('a world naming remove_instance_variable keeps the tests',
          variant(src: "#{SRC}$un_x.remove_instance_variable(:@maybe) if $un_never\n"))
kept.call('a world naming Marshal.dump keeps the tests', variant(src: "#{SRC}Marshal.dump($un_x) if $un_never\n"))
kept.call('a native spelling mrb_iv_foreach keeps the tests',
          variant(native: [['un_native.c', "void un_walk(mrb_state* mrb, mrb_value o) { mrb_iv_foreach(mrb, o, 0, 0); }\n"]]))

DRIVER = <<~RUBY
  #{Bc2cppStepCheck::SHOW}
  b = UnBase.new(0)
  show('unset') { [b.pair, b.late, b.memo, b.memo] }
  show('set') { [UnBase.new(3).pair, b.set_late(:l).pair, b.late] }
  show('left') { [UnLeft.new(2).triple, UnLeft.new(3).set_extra(:e).triple, UnLeft.new(-1).pair] }
  show('ivar_get') { [b.instance_variable_get(:@maybe), UnLeft.new(2).instance_variable_get(:@left)] }
  show('ivar_set') { c = UnBase.new(0); c.instance_variable_set(:@maybe, 5); c.instance_variable_set(:@late, nil); c.pair }
  show('dup') { d = UnLeft.new(2).dup; e = d.clone; e.set_extra(1); [d.triple, e.triple, d.dup.memo] }
  show('gc stress') do
    GC.stress = true if GC.respond_to?(:stress=)
    out = (1..12).map { |i| i.odd? ? UnLeft.new(i).triple : UnBase.new(i - 6).pair }
    GC.stress = false if GC.respond_to?(:stress=)
    out
  end
  puts 'end'
RUBY

suite.behaviour(DRIVER)
suite.finish
