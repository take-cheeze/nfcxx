#!/usr/bin/env ruby
# $! in an ensure clause (tests/mrbbc/ensure_errinfo): the pending exception while an ensure runs during an exception, nil while it
# runs without one, the enclosing rescue's exception seen from a nested ensure, a return and a raise out of an ensure, and the main
# program's ensure during an uncaught error. Compiled through mrbbc and compared with CRuby 4.0.6's stdout and exit status across
# the value layouts and GC modes.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/ensure_errinfo/program.rb')
checks = 0
Dir.mktmpdir('mrbbc-ensure-errinfo') do |dir|
  expected_out, _err, expected_status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, program)
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "ensure-errinfo-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "ensure errinfo layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless
        status.exitstatus == expected_status.exitstatus && out.b == expected_out.b
      checks += 1
    end
  end
end
puts "Ensure errinfo: 1 program, #{checks} differential checks passed (3 layouts, default/stress GC)"
