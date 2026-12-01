#!/usr/bin/env ruby
# Unqualified constants in class methods read the lexical scopes innermost first, then the top level. Compiled through
# mrbbc and compared with CRuby's stdout and exit status (tests/mrbbc/lexical).
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/lexical/program.rb')
entry = File.join(root, 'tests/mrbbc/lexical/entry.rb')
probes = %w[level outer_only top missing]
checks = 0
Dir.mktmpdir('mrbbc-lexical') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, File.read(program) + "\n" + File.read(entry))
  expected = probes.map do |name|
    out, _err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, reference, name)
    [out.b, status.exitstatus]
  end
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program, entry], output: File.join(dir, "lexical-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      probes.each_with_index do |name, index|
        out, _err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, name)
        got = [out.b, status.exitstatus]
        raise "#{name} layout=#{value} GC=#{threshold.inspect}: got #{got.inspect}, CRuby #{expected[index].inspect}" unless got == expected[index]
        checks += 1
      end
    end
  end
end
puts "Lexical constants: #{probes.size} cases, #{checks} differential checks passed (3 layouts, default/stress GC)"
