#!/usr/bin/env ruby
# Class variables (GETCV, SETCV, ||= and defined?(@@x) of a class method), compiled through mrbbc and compared
# with CRuby's stdout and exit status (tests/mrbbc/classvars). An uncaught NameError must end the program with status 1.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/classvars/program.rb')
entry = File.join(root, 'tests/mrbbc/classvars/entry.rb')
probes = %w[bump count_defined lazy_defined_before lazy lazy_defined_after missing]
checks = 0
Dir.mktmpdir('mrbbc-classvars') do |dir|
  # Each probe is a separate run: the class variables persist within a process, so the order of the probes is part of the case.
  expected = probes.map do |name|
    reference = File.join(dir, 'reference.rb')
    File.write(reference, File.read(program) + "\n" + File.read(entry))
    out, _err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, reference, name)
    [out.b, status.exitstatus]
  end
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program, entry], output: File.join(dir, "classvars-#{value}"),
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
puts "Class variables: #{probes.size} cases, #{checks} differential checks passed (3 layouts, default/stress GC)"
