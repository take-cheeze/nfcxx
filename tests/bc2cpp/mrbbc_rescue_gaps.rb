#!/usr/bin/env ruby
# Rescue gaps (tests/mrbbc/rescue_gaps): Class#name of builtin, nested and rescued classes, $! inside a rescue clause (nil after
# it, and in the modifier), a bare raise in a method or block that a clause calls (it re-raises $!), a return and a loop's break out
# of a clause, and the encoding errors' exact messages. Compiled through mrbbc and compared with CRuby 4.0.6's stdout and exit
# status across the value layouts and GC modes.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/rescue_gaps/program.rb')
checks = 0
Dir.mktmpdir('mrbbc-rescue-gaps') do |dir|
  expected_out, expected_err, expected_status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, program)
  raise "CRuby exited #{expected_status.exitstatus}: #{expected_err}" unless expected_status.exitstatus == 0
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "rescue-gaps-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "rescue gaps layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless
        status.exitstatus == expected_status.exitstatus && out.b == expected_out.b
      checks += 1
    end
  end
end
puts "Rescue gaps: 1 program, #{checks} differential checks passed (3 layouts, default/stress GC)"
