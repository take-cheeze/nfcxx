#!/usr/bin/env ruby
# frozen_string_literal: true

# PROC_SPEC_LAZY (codegen_block_fallback.rb): a core body whose every registration the closed build leaves out registers
# its blocks' Proc#arity / Proc#parameters specs where the proc is made, not at static init, so a body nothing reaches
# keeps no spec row and the linker drops its blocks with it.
#
#   - such a body's spec has a note function and no static registration; the code that makes its proc calls the note;
#   - a body that keeps a registration keeps the static one, and BC2CPP_PROC_SPEC_LAZY=0 keeps it for every body;
#   - an alias the build still registers keeps the body's spec static;
#   - behaviour: a block of the left-out body reached through a direct call answers Proc#arity and Proc#parameters as the
#     interpreter does (skipped without a full-core libmruby).
#   - PROC_SPEC_CHUNK (proc_spec_chunk.rb): the static rows of a translation unit are one table under one registration,
#     inside a sharded main file's methods section and only from the arm that section ends in; =0 keeps one per row.
#
# Usage: MRBC=path/to/mrbc [BC2CPP_MRUBY_FULL=dir | BC2CPP_FULL_BUILD_DIR=dir] ruby scripts/bc2cpp/proc_spec_lazy_check.rb

require 'json'
require 'tmpdir'
require_relative 'fixture_runtime'
require_relative '../../tools/bc2cpp/static_dispatch_lists'
require_relative '../../tools/bc2cpp/proc_spec_chunk'

suite = Bc2cppStepCheck.new('proc_spec_lazy_check')

SRC = <<~RUBY
  class LzFix
    def lz_gone
      proc { |a, b| a }
    end

    def lz_aliased
      proc { |a, b, c| a }
    end
    alias lz_alias lz_aliased

    def lz_kept
      pr = lz_gone
      [pr.arity, pr.parameters, lz_aliased.arity, proc { |x| x }.arity]
    end
  end
RUBY
OWNERS = %w[LzFix].freeze
DRIVER = Bc2cppStepCheck::SHOW + <<~'RUBY'
  show('kept') { LzFix.new.lz_kept }
  puts 'end'
RUBY

lists_dir = Dir.mktmpdir('proc-spec-lazy-lists')
at_exit { FileUtils.remove_entry(lists_dir) }
lists = StaticDispatchLists::KEYS.to_h { |key| [key, []] }
lists['core_left_out'] = %w[LzFix#lz_gone LzFix#lz_aliased]
lists_path = File.join(lists_dir, 'static_dispatch_lists.json')
File.write(lists_path, JSON.generate(lists.merge('digest' => 'proc-spec-lazy-check')))

saved = %w[BC2CPP_STATIC_DISPATCH_LISTS BC2CPP_BUILD_NAME BC2CPP_PROC_SPEC_LAZY BC2CPP_PROC_SPEC_CHUNK].to_h { |k| [k, ENV[k]] }
generate = lambda do |lazy, chunk = true|
  ENV['BC2CPP_STATIC_DISPATCH_LISTS'] = lists_path
  ENV['BC2CPP_BUILD_NAME'] = 'closed'
  lazy ? ENV.delete('BC2CPP_PROC_SPEC_LAZY') : ENV['BC2CPP_PROC_SPEC_LAZY'] = '0'
  chunk ? ENV.delete('BC2CPP_PROC_SPEC_CHUNK') : ENV['BC2CPP_PROC_SPEC_CHUNK'] = '0'
  # Under 3rd/mruby/mrblib/ the fixture is core Ruby (CoreDefs.core_source?), whose left-out bodies the rule covers.
  suite.generate(SRC, OWNERS, path: '3rd/mruby/mrblib/lz_fix.rb')
ensure
  saved.each { |k, v| v ? ENV[k] = v : ENV.delete(k) }
end

off = generate.call(false)
suite.check('BC2CPP_PROC_SPEC_LAZY=0: every spec of the fixture is registered at static init',
            !off.match?(/static void bc2cpp_proc_spec_\d+_note\(/))
# Generated before the chunked text, whose build the behaviour run below compiles.
unchunked = generate.call(true, false)
code = generate.call(true)
spec_of = lambda do |fn|
  code[/static const Bc2cppProcSpec (bc2cpp_proc_spec_\d+)_row0 = \{ \(const void\*\)&#{fn}\w*,/, 1]
end
gone = spec_of.call('LzFix_lz_gone_block_fallback_')
aliased = spec_of.call('LzFix_lz_aliased_block_fallback_')
kept = spec_of.call('LzFix_lz_kept_block_fallback_')
suite.check('the three bodies compile with a spec each', gone && aliased && kept)
if gone && aliased && kept
  suite.check('the left-out body\'s spec has a note and no static registration',
              code.include?("static void #{gone}_note(mrb_state* M) {") && !code.include?("static const int #{gone} ="))
  suite.check('the note registers the row once and installs the Proc methods',
              code[/static void #{gone}_note\(mrb_state\* M\) \{.*?^\}/m].to_s
                .match?(/if \(!done\) \{ done = true; bc2cpp_proc_spec_register\(&#{gone}_row0\); bc2cpp_proc_specs_install\(M\); \}/))
  suite.check('the code that makes the left-out body\'s proc calls its note first',
              code.match?(/^\s*#{gone}_note\(M\);\n\s*mrb_value bc2cpp_blk_env_\d+\[\] = /))
  table = code[/^static const Bc2cppProcSpec\* const bc2cpp_proc_spec_rows\[\] = \{ ([^}]*) \};$/, 1].to_s.split(', ')
  suite.check('a body that keeps a registration keeps its spec static', table.include?("&#{kept}_row0"))
  suite.check('a body registered under an alias keeps its spec static', table.include?("&#{aliased}_row0"))
  suite.check('PROC_SPEC_CHUNK: one table and one registration, no static registration per row',
              !table.include?("&#{gone}_row0") && code.scan('bc2cpp_proc_spec_register(&bc2cpp_proc_spec_chunk)').size == 1 &&
              [kept, aliased].none? { |id| code.include?("static const int #{id} = ") } &&
              code.include?("static Bc2cppProcSpecChunk bc2cpp_proc_spec_chunk = { bc2cpp_proc_spec_rows, #{table.size}, nullptr };"))
  suite.check('BC2CPP_PROC_SPEC_CHUNK=0: each static row has its own registration and there is no table',
              unchunked.include?("static const int #{kept} = bc2cpp_proc_spec_register(&#{kept}_row0);") &&
              unchunked.include?("static const int #{aliased} = bc2cpp_proc_spec_register(&#{aliased}_row0);") &&
              !unchunked.include?('Bc2cppProcSpecChunk bc2cpp_proc_spec_chunk'))
end

# The pass on a sharded main file: the rows of its methods section join the table inside the closing
# `#ifndef BC2CPP_SHARD_PRELUDE_ONLY`; one in another arm, in the prelude or in a body stays as it was.
reg = ->(n) { "static const int bc2cpp_proc_spec_#{n} = bc2cpp_proc_spec_register(&bc2cpp_proc_spec_#{n}_row0);\n" }
main = "#{reg.call(1)}#ifndef BC2CPP_SHARD_PRELUDE_ONLY\n#{reg.call(2)}#if X\n#{reg.call(3)}#else\n#{reg.call(4)}#endif\n" \
       "void f() {\n#{reg.call(5)}}\n#{reg.call(6)}#endif // BC2CPP_SHARD_PRELUDE_ONLY\n"
out = ProcSpecChunk.rewrite(main)
suite.check('PROC_SPEC_CHUNK: a sharded main file moves only its methods section\'s own-arm rows, in order',
            out.include?('bc2cpp_proc_spec_rows[] = { &bc2cpp_proc_spec_2_row0, &bc2cpp_proc_spec_6_row0 };') &&
            [1, 3, 4, 5].all? { |n| out.include?(reg.call(n)) } && [2, 6].none? { |n| out.include?(reg.call(n)) } &&
            out.end_with?("bc2cpp_proc_spec_register(&bc2cpp_proc_spec_chunk);\n#endif // BC2CPP_SHARD_PRELUDE_ONLY\n"))
suite.check('PROC_SPEC_CHUNK: a unit with no movable row is left as it was', ProcSpecChunk.rewrite("void g() {}\n") == "void g() {}\n")
suite.check('lz_kept reaches lz_gone without a lookup', code.include?('LzFix_lz_gone_impl('))

suite.behaviour(DRIVER, same: false) do |interpreted, compiled|
  suite.check('Proc#arity and #parameters of the lazily registered block answer as interpreted',
              interpreted == compiled && compiled.first.to_s.include?('[2, [[:opt, :a], [:opt, :b]], 3, 1]'))
  suite.report_diff(interpreted, compiled) unless interpreted == compiled
end
suite.finish
