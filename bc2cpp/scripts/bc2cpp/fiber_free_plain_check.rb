#!/usr/bin/env ruby
# frozen_string_literal: true

# FIBER_FREE_PLAIN (codegen_method.rb): when CORE_FIBER_FREE holds for the build (its lists' unmade_classes name Fiber),
# no method or block takes a resumable form and the generated code has no fiber runtime.
#
#   - with the proof: no step function, block step maker, Fiber body site or bc2cpp_resumable_init / bc2cpp_fiber_define;
#   - BC2CPP_FIBER_FREE_PLAIN=0, or lists without the proof, keep the Fiber root, its callee's step and the block step;
#   - behaviour: the plain forms print what the interpreter does (skipped without a full-core libmruby).
#
# Usage: MRBC=path/to/mrbc [BC2CPP_MRUBY_FULL=dir | BC2CPP_FULL_BUILD_DIR=dir] ruby scripts/bc2cpp/fiber_free_plain_check.rb

require 'json'
require 'tmpdir'
require_relative 'fixture_runtime'
require_relative '../../tools/bc2cpp/static_dispatch_lists'

suite = Bc2cppStepCheck.new('fiber_free_plain_check')

SRC = <<~RUBY
  class FfFix
    def initialize(a)
      @a = a
    end

    # A block that yields the method's block: a block step under a Fiber.
    def each
      @a.each { |x| yield x * 2 }
      self
    end

    def sum
      t = 0
      each { |v| t += v }
      t
    end

    # A Fiber.new root and a callee that suspends it; never run.
    def gen
      Fiber.new { produce }
    end

    def produce
      Fiber.yield 1
      2
    end
  end
RUBY
OWNERS = %w[FfFix].freeze
DRIVER = Bc2cppStepCheck::SHOW + <<~'RUBY'
  show('sum') { FfFix.new([1, 2, 3]).sum }
  show('each') { r = []; FfFix.new([4, 5]).each { |v| r << v }; r }
  puts 'end'
RUBY

lists_dir = Dir.mktmpdir('fiber-free-plain-lists')
at_exit { FileUtils.remove_entry(lists_dir) }
write_lists = lambda do |name, unmade|
  lists = StaticDispatchLists::KEYS.to_h { |key| [key, []] }
  lists['unmade_classes'] = unmade
  path = File.join(lists_dir, "#{name}.json")
  File.write(path, JSON.generate(lists.merge('digest' => 'fiber-free-plain-check')))
  path
end
proven = write_lists.call('proven', %w[Fiber])
unproven = write_lists.call('unproven', [])

saved = %w[BC2CPP_STATIC_DISPATCH_LISTS BC2CPP_BUILD_NAME BC2CPP_FIBER_FREE_PLAIN].to_h { |k| [k, ENV[k]] }
generate = lambda do |lists_path, plain|
  ENV['BC2CPP_STATIC_DISPATCH_LISTS'] = lists_path
  ENV['BC2CPP_BUILD_NAME'] = 'closed'
  plain ? ENV.delete('BC2CPP_FIBER_FREE_PLAIN') : ENV['BC2CPP_FIBER_FREE_PLAIN'] = '0'
  suite.generate(SRC, OWNERS)
ensure
  saved.each { |k, v| v ? ENV[k] = v : ENV.delete(k) }
end

resumable = lambda do |code|
  {
    root: code.include?('FfFix_produce_step('),
    block_step: code.match?(/static Bc2cppFiberFrame\* FfFix_each__blk\d+\w*_step_maker\(/),
    fiber_body: code.include?('bc2cpp_fiber_new_body(') || code.include?('bc2cpp_fiber_new_step('),
    init: code.include?('bc2cpp_resumable_init(M)'),
    runtime: code.include?('bc2cpp_fiber_define(')
  }
end

off = resumable.call(generate.call(proven, false))
suite.check("BC2CPP_FIBER_FREE_PLAIN=0: the Fiber root's callee, the block step and the fiber runtime stay (#{off})",
            off.values_at(:root, :block_step, :init, :runtime).all?)
open = resumable.call(generate.call(unproven, true))
suite.check("lists without CORE_FIBER_FREE: the resumable forms stay (#{open})", open.values_at(:root, :block_step, :init).all?)
on = resumable.call(generate.call(proven, true))
suite.check("CORE_FIBER_FREE: no resumable form and no fiber runtime (#{on})", on.values.none?)

suite.behaviour(DRIVER)
suite.finish
