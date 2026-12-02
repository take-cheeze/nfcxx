#!/usr/bin/env ruby
# Lambdas (tests/mrbbc/lambda) that read no local of their creator: each result and exit status must match CRuby's, for the
# three value layouts and both GC modes. A lambda is strict: a wrong argument count is ArgumentError.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
program = File.join(root, 'tests/mrbbc/lambda/program.rb')
entry = File.join(root, 'tests/mrbbc/lambda/entry.rb')
cases = %w[plain noargs ret strict rescued_arity]
checks = 0
Dir.mktmpdir('mrbbc-lambda') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, File.read(program) + "\n" + File.read(entry))
  expected = cases.map do |name|
    out, _err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, reference, name)
    [out.b, status.exitstatus]
  end
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program, entry], output: File.join(dir, "lambda-#{value}"),
                                      return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |name, index|
        out, _err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, name)
        got = [out.b, status.exitstatus]
        raise "lambda #{name} layout=#{value} GC=#{threshold.inspect}: got #{got.inspect}, CRuby #{expected[index].inspect}" unless got == expected[index]
        checks += 1
      end
    end
  end
end
puts "Lambdas: #{cases.size} cases, #{checks} differential checks passed (3 layouts, default/stress GC)"
