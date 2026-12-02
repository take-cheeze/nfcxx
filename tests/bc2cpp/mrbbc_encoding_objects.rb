#!/usr/bin/env ruby
# Encoding objects (tests/mrbbc/encoding_objects): String#encoding and the Encoding constants on UTF-8, ASCII-8BIT and US-ASCII, compiled
# through mrbbc and compared with CRuby's stdout and exit status across the value layouts and GC modes.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/encoding_objects/program.rb')
checks = 0
Dir.mktmpdir('mrbbc-encoding-objects') do |dir|
  expected_out, _err, expected_status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, program)
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "encoding-objects-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "encoding layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless
        status.exitstatus == expected_status.exitstatus && out.b == expected_out.b && err.empty?
      checks += 1
    end
  end
end
puts "Encoding objects: #{checks} differential checks passed (6 probes, 3 layouts, default/stress GC)"
