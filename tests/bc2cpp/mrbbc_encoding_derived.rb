#!/usr/bin/env ruby
# String#encode options (tests/mrbbc/encoding_options): invalid:/undef: replacement, encode!, scrub!, and ensure_utf8, compiled
# through mrbbc and compared with CRuby's stdout and exit status across the value layouts and GC modes.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/encoding_derived/program.rb')
checks = 0
Dir.mktmpdir('mrbbc-encoding-derived') do |dir|
  expected_out, _err, expected_status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, program)
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "encoding-derived-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "derived layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless
        status.exitstatus == expected_status.exitstatus && out.b == expected_out.b
      checks += 1
    end
  end
end
puts "Derived String encodings: #{checks} differential checks passed (1 program, uncaught error exit, 3 layouts, default/stress GC)"
