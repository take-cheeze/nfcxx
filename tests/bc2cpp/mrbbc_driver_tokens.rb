#!/usr/bin/env ruby
# Native method world for the actual driver tokenizers; no response-file expansion, Struct state or rescue adapter.
require 'open3'
require 'prism'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'
require_relative 'mrbbc_harness'

root = File.expand_path('../..', __dir__)
def definitions(path)
  parsed = Prism.parse_file(path)
  raise "cannot parse #{path}" unless parsed.success?
  nodes = {}
  queue = [parsed.value]
  until queue.empty?
    node = queue.shift
    nodes[node.name] = node.location.slice if node.is_a?(Prism::DefNode) || node.is_a?(Prism::ConstantWriteNode)
    queue.concat(node.compact_child_nodes)
  end
  nodes
end
response = definitions(File.join(root, 'scripts/response-file.rb'))
options = definitions(File.join(root, 'scripts/driver-options.rb'))
source = %i[WHITESPACE_BYTES BACKSLASH SINGLE_QUOTE DOUBLE_QUOTE].map { |name| response.fetch(name) }.join("\n") + "\n"
source << response.fetch(:split_response_text) << "\n" << options.fetch(:split_wp_fields) << "\n"
source << <<~'RUBY_SOURCE'
  input = $stdin.read
  words = ARGV[0] == "response" ? split_response_text(input) : split_wp_fields(input)
  $stdout.write("#{words.size};")
  words.each { |word| $stdout.write("#{word.bytesize}:#{word};") }
  0
RUBY_SOURCE
cases = Dir.glob(File.join(root, 'tests/nfcc/response/*.rsp')).sort.filter_map do |path|
  ['response', File.binread(path)] if File.file?(path)
end
["", " \t\r\n\f\v", "'' \"\"", "unterminated 'quoted", "tail\\", "a\\ b 'c d' \"e\\\"f\"",
 "nul\0inside \xff\xfe", (0..255).to_a.pack('C*'), "日本語 'quoted text'"].each do |input|
  cases << ['response', input.b]
end
['', ',', ',,', 'a,', ',a', 'a,,b,', '-DNAME=1,-Ipath,-MD,deps.d', '-MT,a b,-MQ,c', "日本語,,x,",
 "a\0b,\xff\xfe,", (0..255).to_a.pack('C*')].each { |input| cases << ['wp', input.b] }
checks = 0
primitive_checks = 0
Dir.mktmpdir('mrbbc-driver-tokens') do |dir|
  program = File.join(dir, 'tokens.rb')
  File.write(program, source)
  expected = MrbbcHarness.map(cases) do |mode, input|
    out, err, status = MrbbcHarness.ruby(program, mode, stdin_data: input)
    raise "tokenizer reference failed: #{err}" unless status.success? && err.empty?
    out.b
  end
  lines = File.readlines(File.join(root, 'tests/mrbbc/lower/str_each_byte.rb'))
  primitive = File.join(dir, 'bytes.rb')
  File.write(primitive, lines[0...-1].join + "$stdout.write((#{lines.last.strip}).inspect)\n0\n")
  primitive_expected, err, status = MrbbcHarness.ruby(primitive)
  raise "byte reference failed: #{err}" unless status.success? && err.empty?
  MrbbcHarness.map(%w[8 4 16]) do |value|
    # the layouts run at once: each writes its small programs and bc2cpp's outputs in a directory of its own
    layout_dir = File.join(dir, value)
    Dir.mkdir(layout_dir)
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "tokens-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |(mode, input), index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, mode, stdin_data: input)
        raise "tokenizer #{index} layout=#{value} GC=#{threshold.inspect} status=#{status.inspect}: #{out.inspect} #{err}" unless status.success? && err.empty? && out.b == expected[index]
        MrbbcHarness.synchronize { checks += 1 }
      end
    end
    exe = ScriptWorldMrbbcBuild.build(sources: [primitive], output: File.join(dir, "bytes-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "bytes layout=#{value} GC=#{threshold.inspect} status=#{status.inspect}: #{out.inspect} #{err}" unless status.success? && err.empty? && out.b == primitive_expected.b
      MrbbcHarness.synchronize { primitive_checks += 1 }
    end
    {
      'block' => ['"a".each_byte(&1)', 'TypeError'],
      'receiver' => ['[1].each_byte { |byte| byte }', 'NoMethodError'],
      'copy_receiver' => ['[1].b', 'NoMethodError']
    }.each do |name, (body, error)|
      test = File.join(layout_dir, "#{name}.rb")
      File.write(test, body + "\n")
      exe = ScriptWorldMrbbcBuild.build(sources: [test], output: File.join(dir, "#{name}-#{value}"), value: value)
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => '1' }, exe)
      raise "#{name}: #{out.inspect} #{err}" unless status.exitstatus == 1 && out.empty? && err.include?("(#{error})")
      MrbbcHarness.synchronize { primitive_checks += 1 }
    end
    # each_byte(&nil) is each_byte without a block: an Enumerator
    test = File.join(layout_dir, 'nil_block.rb')
    File.write(test, "p \"ab\".each_byte(&nil).to_a\n")
    exe = ScriptWorldMrbbcBuild.build(sources: [test], output: File.join(dir, "nil_block-#{value}"), value: value)
    out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => '1' }, exe)
    raise "nil_block: #{out.inspect} #{err}" unless status.success? && out == "[97, 98]\n"
    MrbbcHarness.synchronize { primitive_checks += 1 }
    { 'arity' => '"a".each_byte(1) { 0 }', 'copy_arity' => '"a".b(1)' }.each do |name, body|
      test = File.join(layout_dir, "#{name}.rb")
      File.write(test, body + "\n")
      env = { 'OUT_DIR' => layout_dir, 'OUT_SYMBOL' => 'refused', 'BC2CPP_NO_MRBC' => '1', 'BC2CPP_WORLD_ROOT' => layout_dir }
      out, err, status = Open3.capture3(env, RbConfig.ruby, File.join(root, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'),
                                      "--mrbbc-value=#{value}", test)
      raise "#{name} must refuse: #{err}" unless status.exitstatus == 3 && out.empty? && err.include?('refused:')
      MrbbcHarness.synchronize { primitive_checks += 1 }
    end
  end
end
puts "Driver tokenizer methods: #{cases.size} cases, #{checks} differential checks passed"
puts "String byte primitives: #{primitive_checks} differential/error/refusal checks passed"
