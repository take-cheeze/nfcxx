#!/usr/bin/env ruby
# Operator-named methods the program defines (def [], def %, def -@, ...): tests/mrbbc/opdefs compared with CRuby. Each
# probe's result and exit status must match CRuby's, through the lowering, for the three value layouts and both GC modes.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/opdefs/program.rb')
entry = File.join(root, 'tests/mrbbc/opdefs/entry.rb')
probes = %w[index store mod and or pow cmp neg pos inv]
args = %w[a b]
cases = probes.product(args)
checks = 0
Dir.mktmpdir('mrbbc-opdefs') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, File.read(program) + "\n" + File.read(entry))
  expected = cases.map do |name, arg|
    out, _err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, reference, name, arg)
    [out.b, status.exitstatus]
  end
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program, entry], output: File.join(dir, "opdefs-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |(name, arg), index|
        out, _err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, name, arg)
        got = [out.b, status.exitstatus]
        raise "opdefs #{name} #{arg} layout=#{value} GC=#{threshold.inspect}: got #{got.inspect}, CRuby #{expected[index].inspect}" unless got == expected[index]
        checks += 1
      end
    end
  end
end
puts "Operator-named methods: #{cases.size} cases, #{checks} differential checks passed (3 layouts, default/stress GC)"
