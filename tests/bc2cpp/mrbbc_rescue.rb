#!/usr/bin/env ruby
# Method-level rescue (a protected region of mrb_lower.cpp): the fixtures in tests/mrbbc/rescue compared with CRuby. Each
# result must match CRuby's stdout and exit status: a rescued value, a return inside the region, a value computed from a
# local, and an error that no clause lists (it propagates and ends the program with status 1).
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/rescue/program.rb')
entry = File.join(root, 'tests/mrbbc/rescue/entry.rb')
methods = %w[plain broad user_only computed]
args = [nil, 'ok', 'arg', 'type', 'rt', 'user']
cases = methods.product(args).map { |name, arg| [name, arg.nil? ? '~' : arg] }
checks = 0
Dir.mktmpdir('mrbbc-rescue') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, File.read(program) + "\n" + File.read(entry))
  expected = cases.map do |args|
    out, _err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, reference, *args)
    [out.b, status.exitstatus]
  end
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program, entry], output: File.join(dir, "rescue-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, _err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        got = [out.b, status.exitstatus]
        raise "rescue #{args.inspect} layout=#{value} GC=#{threshold.inspect}: got #{got.inspect}, CRuby #{expected[index].inspect}" unless got == expected[index]
        checks += 1
      end
    end
  end
end
puts "Method-level rescue: #{cases.size} cases, #{checks} differential checks passed (3 layouts, default/stress GC)"
