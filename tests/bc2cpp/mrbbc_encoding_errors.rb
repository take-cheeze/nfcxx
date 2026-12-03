#!/usr/bin/env ruby
# Encoding conversion errors as builtin classes (tests/mrbbc/encoding_errors): each error is rescued by its own class, by
# EncodingError and by StandardError, and a clause for another class passes it on. Compiled through mrbbc and compared with
# CRuby's stdout and exit status across the value layouts and GC modes.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/encoding_errors/program.rb')
checks = 0
Dir.mktmpdir('mrbbc-encoding-errors') do |dir|
  expected_out, _err, expected_status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, program)
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "encoding-errors-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "encoding errors layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless
        status.exitstatus == expected_status.exitstatus && out.b == expected_out.b
      checks += 1
    end
  end
end
puts "Encoding error classes: #{checks} differential checks passed (1 program, 33 probes, the messages compared exactly, 3 layouts, default/stress GC)"
