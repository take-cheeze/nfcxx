#!/usr/bin/env ruby
# Post-splat destructuring (vm.c's OP_APOST): tests/mrbbc/apost compared with CRuby over sources of several lengths, nil and a
# plain value, for the three value layouts and both GC modes.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/apost/program.rb')
entry = File.join(root, 'tests/mrbbc/apost/entry.rb')
probes = %w[split_tail split_pre]
args = %w[a b c d e f]
cases = probes.product(args)
checks = 0
Dir.mktmpdir('mrbbc-apost') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, File.read(program) + "\n" + File.read(entry))
  expected = cases.map do |name, arg|
    out, _err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, reference, name, arg)
    [out.b, status.exitstatus]
  end
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program, entry], output: File.join(dir, "apost-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |(name, arg), index|
        out, _err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, name, arg)
        got = [out.b, status.exitstatus]
        raise "apost #{name} #{arg} layout=#{value} GC=#{threshold.inspect}: got #{got.inspect}, CRuby #{expected[index].inspect}" unless got == expected[index]
        checks += 1
      end
    end
  end
end
puts "Post-splat destructuring: #{cases.size} cases, #{checks} differential checks passed (3 layouts, default/stress GC)"
