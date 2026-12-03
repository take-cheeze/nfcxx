#!/usr/bin/env ruby
# Nested rescue (tests/mrbbc/nested_rescue): a begin/rescue inside a rescue clause, a rescue in a rescue's body, and the same
# inside a block. Each form's inner clause catches its own region, an error raised from a clause reaches the outer region, and
# $! is the outer exception again after the inner clause. Compiled through mrbbc and compared with CRuby 4.0.6's stdout and
# exit status across the value layouts and GC modes.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/nested_rescue/program.rb')
checks = 0
Dir.mktmpdir('mrbbc-nested-rescue') do |dir|
  expected_out, expected_err, expected_status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, program)
  raise "CRuby exited #{expected_status.exitstatus}: #{expected_err}" unless expected_status.exitstatus == 0
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "nested-rescue-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "nested rescue layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless
        status.exitstatus == expected_status.exitstatus && out.b == expected_out.b
      checks += 1
    end
  end
end
puts "Nested rescue: 1 program, #{checks} differential checks passed (3 layouts, default/stress GC)"
