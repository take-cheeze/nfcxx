#!/usr/bin/env ruby
# Method-level rescue inside ensure (two protected regions of mrb_lower.cpp: the body, then the rescue clause, with the ensure
# clause after both): the fixtures in tests/mrbbc/ensure_rescue compared with CRuby. Each result (stdout, including the clause
# trail in $log) and exit status must match CRuby's: a rescued error, an error no clause takes (it propagates after the ensure
# clause, status 1), an error the rescue clause raises, a return out of the body or the rescue clause, a return in the ensure
# clause that swallows a pending error, a rescue with several classes or none, and the normal completion. The main program
# has the same shape at the top level (tests/mrbbc/ensure_rescue/main.rb).
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/ensure_rescue/program.rb')
entry = File.join(root, 'tests/mrbbc/ensure_rescue/entry.rb')
main = File.join(root, 'tests/mrbbc/ensure_rescue/main.rb')
methods = %w[rescued unmatched rescue_raises ret_body ret_rescue swallow multi two_clauses missing_class bare nested_if normal]
args = [nil, 'ok', 'err', 'other', 'rt']
cases = methods.product(args).map { |name, arg| [name, arg.nil? ? '~' : arg] }
main_cases = [[], %w[ok], %w[err], %w[arg]]
env = { 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }
checks = 0
Dir.mktmpdir('mrbbc-ensure-rescue') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, File.read(program) + "\n" + File.read(entry))
  expected = cases.map do |args|
    out, _err, status = Open3.capture3(env, RbConfig.ruby, reference, *args)
    [out.b, status.exitstatus]
  end
  main_expected = main_cases.map do |args|
    out, _err, status = Open3.capture3(env, RbConfig.ruby, main, *args)
    [out.b, status.exitstatus]
  end
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program, entry], output: File.join(dir, "ensure-rescue-#{value}"),
                                      return_status: true, value: value)
    main_exe = ScriptWorldMrbbcBuild.build(sources: [main], output: File.join(dir, "ensure-rescue-main-#{value}"),
                                           return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        got = [out.b, status.exitstatus]
        raise "ensure-rescue #{args.inspect} layout=#{value} GC=#{threshold.inspect}: got #{got.inspect}, CRuby #{expected[index].inspect}; stderr: #{err.inspect}" unless got == expected[index]
        checks += 1
      end
      main_cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, main_exe, *args)
        got = [out.b, status.exitstatus]
        raise "ensure-rescue main #{args.inspect} layout=#{value} GC=#{threshold.inspect}: got #{got.inspect}, CRuby #{main_expected[index].inspect}; stderr: #{err.inspect}" unless got == main_expected[index]
        checks += 1
      end
    end
  end
end
puts "Method-level rescue inside ensure: #{cases.size} method cases and #{main_cases.size} main-program cases, #{checks} differential checks passed (3 layouts, default/stress GC)"
