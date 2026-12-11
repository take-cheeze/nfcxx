#!/usr/bin/env ruby
# Unchanged SSA tokenizer methods, compiled against the binary input contract used by file readers.
require 'open3'
require 'prism'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'
require_relative 'mrbbc_harness'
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
program = %i[space_char? quoted_end tokenize].map { |name| nodes.fetch(name) }.join("\n") + "\n"
program << <<~'RUBY_SOURCE'
  tokens = tokenize($stdin.read.b)
  $stdout.write("#{tokens.size};")
  tokens.each { |token| $stdout.write("#{token.bytesize}:#{token};") }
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
checks = 0
Dir.mktmpdir('mrbbc-ssa-tokenizer') do |dir|
  source = File.join(dir, 'tokens.rb')
  File.write(source, program)
  expected = MrbbcHarness.map(cases) do |input|
    out, err, status = MrbbcHarness.ruby(source, stdin_data: input)
    raise "tokenizer reference failed: #{err}" unless status.success? && err.empty?
    out.b
  end
  MrbbcHarness.map(%w[8 4 16]) do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(dir, "tokens-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |input, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, stdin_data: input)
        raise "tokenizer #{index} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless status.success? && err.empty? && out.b == expected[index]
        MrbbcHarness.synchronize { checks += 1 }
      end
    end
  end
end
puts "SSA tokenizer: #{cases.size} cases, #{checks} differential checks passed"
