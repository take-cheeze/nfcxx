#!/usr/bin/env ruby
# Rescue forms (tests/mrbbc/rescue_forms): the bare `rescue => e` and the multi-class clauses over the encoding errors and
# StandardError subclasses, a bare `raise` in a rescue clause (it re-raises the rescued error), the rescue modifier, a block's
# rescue and a rescue in the main program. Compiled through mrbbc and compared with CRuby 4.0.6's stdout and exit status
# across the value layouts and GC modes.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/rescue_forms/program.rb')
checks = 0
Dir.mktmpdir('mrbbc-rescue-forms') do |dir|
  expected_out, _err, expected_status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, program)
  raise "CRuby exited #{expected_status.exitstatus}: #{_err}" unless expected_status.exitstatus == 0
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "rescue-forms-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "rescue forms layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless
        status.exitstatus == expected_status.exitstatus && out.b == expected_out.b
      checks += 1
    end
  end
end
puts "Rescue forms: 1 program, #{checks} differential checks passed (3 layouts, default/stress GC)"
