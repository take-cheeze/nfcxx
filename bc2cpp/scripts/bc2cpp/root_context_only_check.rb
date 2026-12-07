#!/usr/bin/env ruby
# frozen_string_literal: true

# ROOT_CONTEXT_ONLY (codegen_method.rb): when CORE_FIBER_FREE holds for the build (its lists' unmade_classes name Fiber),
# the context is always the root one, so no `M->c == M->root_c` test is emitted in front of a direct core call.
#
#   - with the proof: no root-context test, and the class tests and sends for other receivers stay;
#   - BC2CPP_ROOT_CONTEXT_ONLY=0, or lists without the proof, keep the tests;
#   - behaviour: the compiled calls print what the interpreter does (skipped without a full-core libmruby).
#
# Usage: MRBC=path/to/mrbc [BC2CPP_MRUBY_FULL=dir | BC2CPP_FULL_BUILD_DIR=dir] ruby scripts/bc2cpp/root_context_only_check.rb

require 'json'
require 'tmpdir'
require_relative 'fixture_runtime'
require_relative '../../tools/bc2cpp/static_dispatch_lists'

suite = Bc2cppStepCheck.new('root_context_only_check')

SRC = <<~RUBY
  class RcFix
    def initialize(a)
      @a = a
    end

    # Receiver of unknown class: exact-class arms in front of the send.
    def sum
      t = 0
      @a.each { |x| t += x }
      t
    end

    # An Integer#times loop inlined behind its receiver test.
    def squares(n)
      r = []
      n.times { |i| r << i * i }
      r
    end
  end
RUBY
OWNERS = %w[RcFix].freeze
DRIVER = Bc2cppStepCheck::SHOW + <<~'RUBY'
  show('sum') { RcFix.new([1, 2, 3]).sum }
  show('hash sum') { RcFix.new({ 1 => 2 }).sum }
  show('squares') { RcFix.new([]).squares(4) }
  puts 'end'
RUBY

lists_dir = Dir.mktmpdir('root-context-only-lists')
at_exit { FileUtils.remove_entry(lists_dir) }
write_lists = lambda do |name, unmade|
  lists = StaticDispatchLists::KEYS.to_h { |key| [key, []] }
  lists['unmade_classes'] = unmade
  path = File.join(lists_dir, "#{name}.json")
  File.write(path, JSON.generate(lists.merge('digest' => 'root-context-only-check')))
  path
end
proven = write_lists.call('proven', %w[Fiber])
unproven = write_lists.call('unproven', [])

saved = %w[BC2CPP_STATIC_DISPATCH_LISTS BC2CPP_BUILD_NAME BC2CPP_ROOT_CONTEXT_ONLY].to_h { |k| [k, ENV[k]] }
generate = lambda do |lists_path, on|
  ENV['BC2CPP_STATIC_DISPATCH_LISTS'] = lists_path
  ENV['BC2CPP_BUILD_NAME'] = 'closed'
  on ? ENV.delete('BC2CPP_ROOT_CONTEXT_ONLY') : ENV['BC2CPP_ROOT_CONTEXT_ONLY'] = '0'
  suite.generate(SRC, OWNERS)
ensure
  saved.each { |k, v| v ? ENV[k] = v : ENV.delete(k) }
end

tests = ->(code) { code.scan('M->c == M->root_c').size }

off = generate.call(proven, false)
suite.check("BC2CPP_ROOT_CONTEXT_ONLY=0: the root-context tests stay (#{tests.call(off)})", tests.call(off).positive?)
open = generate.call(unproven, true)
suite.check("lists without CORE_FIBER_FREE: the root-context tests stay (#{tests.call(open)})", tests.call(open).positive?)
on = generate.call(proven, true)
suite.check("CORE_FIBER_FREE: no root-context test (#{tests.call(on)})", tests.call(on).zero?)
suite.check('the inlined Integer#times loop tests the receiver only',
            on.match?(/GUARDED_BLOCK_INLINE :times .*\n\s+if \(mrb_integer_p\(r\d+\)\) \{\n/))
suite.check('the unknown receiver keeps its class tests and the send for other classes',
            on.match?(/if \(mrb_array_p\(r\d+\) && mrb_obj_ptr\(r\d+\)->c == M->array_class\)/))

suite.behaviour(DRIVER)
suite.finish
