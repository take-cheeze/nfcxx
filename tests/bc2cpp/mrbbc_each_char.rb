#!/usr/bin/env ruby
# Pinned byte-oriented String#each_char and the unchanged SSA digit predicate.
require 'open3'
require 'prism'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'
root = File.expand_path('../..', __dir__)
parsed = Prism.parse_file(File.join(root, 'scripts/pathb-ssa-structurize.rb'))
raise 'cannot parse SSA structurizer' unless parsed.success?
nodes = {}
queue = [parsed.value]
until queue.empty?
  node = queue.shift
  nodes[node.name] = node.location.slice if node.is_a?(Prism::DefNode)
  queue.concat(node.compact_child_nodes)
end
program = %i[all_digits?].map { |name| nodes.fetch(name) }.join("\n") + "\n"
program << <<~'RUBY_SOURCE'
  text = $stdin.read.b
  result = text.each_char { |char| $stdout.write("#{char.bytesize}:#{char};") }
  $stdout.write("#{result.equal?(text)};#{all_digits?(text)};")
  0
RUBY_SOURCE
cases = ['', " \t\n\r\f\v", '()', '(a (b c))', '""', '"quoted name"', '$"slot name" &"fn name"',
         '@"data"', '"a\\"b"', '"a\\\\b"', '"unterminated', "\"bad\\\nline\" (tail)",
         'atom"quote', '(const long -42)', "\"a\0b\"", "日本語 \"quoted 日本語\"", (0..255).to_a.pack('C*')].map(&:b)
%w[float_branch switch_default_middle goto_loop].each do |name|
  cases << File.binread(File.join(root, "tests/pathb-ssa/cases/#{name}.ir"))
end
random = Random.new(19_011)
64.times { cases << Array.new(random.rand(0..80)) { random.rand(0..255) }.pack('C*') }
cases.concat(['0', '000123', '123a', '-1', '9' * 4096, '0' * 4096 + 'x'].map(&:b))
checks = 0
Dir.mktmpdir('mrbbc-each-char') do |dir|
  source = File.join(dir, 'chars.rb')
  File.write(source, program)
  expected = cases.map do |input|
    out, err, status = Open3.capture3(RbConfig.ruby, source, stdin_data: input)
    raise "each_char reference failed: #{err}" unless status.success? && err.empty?
    out.b
  end
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(dir, "chars-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |input, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, stdin_data: input)
        raise "each_char #{index} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
    {
      'block' => ['"a".each_char(&1)', 'TypeError'],
      'nil_block' => ['"a".each_char(&nil)', 'NotImplementedError'],
      'receiver' => ['[1].each_char { |char| char }', 'NoMethodError']
    }.each do |name, (body, error)|
      test = File.join(dir, "#{name}.rb")
      File.write(test, body + "\n")
      exe = ScriptWorldMrbbcBuild.build(sources: [test], output: File.join(dir, "#{name}-#{value}"), value: value)
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => '1' }, exe)
      raise "#{name}: #{out.inspect} #{err}" unless status.exitstatus == 1 && out.empty? && err.include?("(#{error})")
      checks += 1
    end
    { 'arity' => '"a".each_char(1) { 0 }', 'no_block' => '"a".each_char' }.each do |name, body|
      test = File.join(dir, "#{name}.rb")
      File.write(test, body + "\n")
      env = { 'OUT_DIR' => dir, 'OUT_SYMBOL' => 'refused', 'BC2CPP_NO_MRBC' => '1', 'BC2CPP_WORLD_ROOT' => dir }
      out, err, status = Open3.capture3(env, RbConfig.ruby, File.join(root, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'),
                                     '--backend=mrbbc', "--mrbbc-value=#{value}", test)
      raise "#{name} must refuse: #{err}" unless status.exitstatus == 3 && out.empty? && err.include?('refused:')
      checks += 1
    end
  end
end
puts "String each_char: #{cases.size} cases, #{checks} differential/error/refusal checks passed"
