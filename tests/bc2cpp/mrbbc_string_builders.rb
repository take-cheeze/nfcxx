#!/usr/bin/env ruby
# String#reverse, center, ljust and rjust, the MatchData substrings and a Hash key snapshot take their receiver's tag
# (tests/mrbbc/string_builders). Compiled through mrbbc and compared with CRuby's stdout and exit status across the value
# layouts and GC modes. A pad with a to_str coercion is refused at run time (a NotImplementedError, exit status nonzero).
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/string_builders/program.rb')
checks = 0
Dir.mktmpdir('mrbbc-string-builders') do |dir|
  expected_out, _err, expected_status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, program)
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "string-builders-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "string builders layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless
        status.exitstatus == expected_status.exitstatus && out.b == expected_out.b
      checks += 1
    end
  end

  # a pad with to_str is converted with it
  coerced = File.join(dir, 'pad_to_str.rb')
  File.write(coerced, <<~RUBY)
    class StrPad
      def to_str
        "-+"
      end
    end
    $stdout.write("before\\n")
    $stdout.write("ab".ljust(5, StrPad.new) + "\\n")
    0
  RUBY
  exe = ScriptWorldMrbbcBuild.build(sources: [coerced], output: File.join(dir, 'string-builders-coerced'),
                                    return_status: true, value: '8')
  out, err, status = Open3.capture3(exe)
  raise "pad to_str: status=#{status.exitstatus} out=#{out.inspect} err=#{err}" unless
    status.success? && err.empty? && out == "before\nab-+-\n"
  checks += 1
end
puts "String builders: #{checks} differential checks passed (1 program over 3 layouts, default/stress GC; 1 pad with to_str)"
