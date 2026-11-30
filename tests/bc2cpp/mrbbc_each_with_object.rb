#!/usr/bin/env ruby
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'
root = File.expand_path('../..', __dir__)
checks = 0
Dir.mktmpdir('mrbbc-each-object') do |dir|
  lines = File.readlines(File.join(root, 'tests/mrbbc/lower/iter_each_obj.rb'))
  program = File.join(dir, 'object.rb')
  File.write(program, lines[0...-1].join + "$stdout.write((#{lines.last.strip}).inspect)\n0\n")
  expected, err, status = Open3.capture3(RbConfig.ruby, program)
  raise "each_with_object reference: #{err}" unless status.success? && err.empty?
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "object-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "each_with_object layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless status.success? && err.empty? && out.b == expected.b
      checks += 1
    end
    { 'block' => ['[].each_with_object([] , &1)', 'TypeError'],
      'nil_block' => ['[].each_with_object([], &nil)', 'NotImplementedError'],
      'symbol' => ['[1].each_with_object(1, &:to_s)', 'NotImplementedError'],
      'receiver' => ['1.each_with_object([]) { 0 }', 'NoMethodError'],
      'hash' => ['{}.each_with_object([]) { 0 }', 'NotImplementedError'],
      'frozen' => ['[1].each_with_object([].freeze) { |item, memo| memo << item }', 'FrozenError'] }.each do |name, (body, error)|
      source = File.join(dir, "#{name}.rb")
      File.write(source, body + "\n")
      exe = ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(dir, "#{name}-#{value}"), value: value)
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => '1' }, exe)
      raise "each_with_object #{name}: #{out.inspect} #{err}" unless status.exitstatus == 1 && out.empty? && err.include?("(#{error})")
      checks += 1
    end
    %w[iter_each_obj_arity iter_each_obj_missing iter_each_obj_noblock].each do |name|
      env = { 'OUT_DIR' => dir, 'OUT_SYMBOL' => 'refused', 'BC2CPP_NO_MRBC' => '1', 'BC2CPP_WORLD_ROOT' => dir }
      out, err, status = Open3.capture3(env, RbConfig.ruby, File.join(root, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'),
                                      '--backend=mrbbc', "--mrbbc-value=#{value}", File.join(root, "tests/mrbbc/lower/err/#{name}.rb"))
      raise "#{name} must refuse: #{out} #{err}" unless status.exitstatus == 3 && out.empty? && err.include?('refused:')
      checks += 1
    end
  end
end
puts "Array#each_with_object: #{checks} differential/error/refusal checks passed"
