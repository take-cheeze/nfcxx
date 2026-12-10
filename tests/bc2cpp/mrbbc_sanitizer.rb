#!/usr/bin/env ruby
# Exercise the sanitizer's new collection operations against CRuby in every layout, including GC stress.
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
fixtures = %w[string_split string_split_empty string_split_limit string_split_limit_space array_include array_pop array_include_mutation]
  .to_h { |name| [name, File.read(File.join(root, "tests/mrbbc/lower/#{name}.rb"))] }
# The counted pop (once refused) has no tests/mrbbc/lower fixture of its own: mruby, which that suite compares with, lacks it.
fixtures['array_pop_count'] = "a = [1, 2, 3, 4, 5]\n[a.pop(2), a.pop(0), a.pop(9), a, [].pop(1)]\n"
checks = 0
Dir.mktmpdir('mrbbc-sanitizer') do |dir|
  fixtures.each do |name, text|
    reference = "#{text}\n"
    # Wrap the final expression once so the native CLI and CRuby both print its value.
    program = File.join(dir, "#{name}.rb")
    File.write(program, "$stdout.write((begin\n#{reference}\nend).inspect)\n0\n")
    expected, err, status = Open3.capture3(RbConfig.ruby, program)
    raise "reference #{name}: #{err}" unless status.success?
    %w[8 4 16].each do |value|
      exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "#{name}-#{value}"),
                                        return_status: true, value: value)
      [nil, '1'].each do |threshold|
        out, error, result = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
        raise "#{name} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{error}" unless result.success? && out.b == expected.b && error.empty?
        checks += 1
      end
    end
  end
  %w[8 4 16].each do |value|
    { 'array_pop_frozen' => 'FrozenError', 'string_split_limit_type' => 'TypeError' }.each do |name, error_class|
      source = File.join(root, "tests/mrbbc/lower/rterr/#{name}.rb")
      exe = ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(dir, "#{name}-#{value}"), value: value)
      out, error, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => '1' }, exe)
      raise "#{name} layout=#{value}: #{out} #{error}" unless !status.success? && out.empty? && error.include?("(#{error_class})")
      checks += 1
    end
  end
end
puts "sanitizer builtins: #{checks} differential/error checks passed"
