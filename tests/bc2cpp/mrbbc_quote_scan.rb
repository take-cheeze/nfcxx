#!/usr/bin/env ruby
# Compile the actual SSA structurizer's byte-string quoted_end method, including returns from its scan loop.
require 'open3'
require 'prism'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'
require_relative 'mrbbc_harness'
root = File.expand_path('../..', __dir__)
path = File.join(root, 'scripts/pathb-ssa-structurize.rb')
parsed = Prism.parse_file(path)
raise 'cannot parse SSA structurizer' unless parsed.success?
queue = [parsed.value]
method = nil
until queue.empty?
  node = queue.shift
  method = node.location.slice if node.is_a?(Prism::DefNode) && node.name == :quoted_end
  queue.concat(node.compact_child_nodes)
end
raise 'missing quoted_end' unless method
entry = <<~'RUBY_SOURCE'
  offset = ARGV[0] == "one" ? 1 : ARGV[0] == "two" ? 2 : ARGV[0] == "past" ? 99 : 0
  ending = quoted_end($stdin.read.b, offset)
  $stdout.write(ending.nil? ? "nil" : ending.to_s)
  0
RUBY_SOURCE
cases = ['', '"', '""', '"text"', '"text" tail', '"a\\"b"', '"a\\\\b"', "\"a\\\nb\"", "\"a\\", "\"a\0b\""].map { |s| ['zero', s.b] }
%w[$ @ &].each { |prefix| cases << ['one', (prefix + '"name" tail').b] }
cases << ['two', 'ab"name" tail'.b]
cases << ['past', '"short"'.b]
cases << ['zero', '"'.b + ((0..255).to_a - [34, 92]).pack('C*') + '"'.b]
(0..255).each { |byte| cases << ['zero', '"\\'.b + [byte].pack('C') + '"'.b] }
random = Random.new(19_010)
64.times do
  cases << ['zero', '"'.b + Array.new(random.rand(0..40)) { random.rand(0..255) }.pack('C*') + '" tail'.b]
end
cases.each do |mode, input|
  offset = { 'zero' => 0, 'one' => 1, 'two' => 2, 'past' => 99 }.fetch(mode)
  raise 'quote corpus lost its opening delimiter' unless input.empty? || mode == 'past' || input.getbyte(offset) == 34
end
checks = 0
method_checks = 0
Dir.mktmpdir('mrbbc-quote-scan') do |dir|
  program = File.join(dir, 'quote.rb')
  File.write(program, method + "\n" + entry)
  expected = MrbbcHarness.map(cases) do |mode, input|
    out, err, status = MrbbcHarness.ruby(program, mode, stdin_data: input)
    raise "quote reference: #{err}" unless status.success? && err.empty?
    out.b
  end
  lines = File.readlines(File.join(root, 'tests/mrbbc/lower/method_loop_return.rb'))
  returns = File.join(dir, 'returns.rb')
  File.write(returns, lines[0...-1].join + "$stdout.write((#{lines.last.strip}).inspect)\n0\n")
  method_expected, err, status = MrbbcHarness.ruby(returns)
  raise "loop return reference: #{err}" unless status.success? && err.empty?
  MrbbcHarness.map(%w[8 4 16]) do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "quote-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |(mode, input), index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, mode, stdin_data: input)
        raise "quote #{index} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless status.success? && err.empty? && out.b == expected[index]
        MrbbcHarness.synchronize { checks += 1 }
      end
    end
    exe = ScriptWorldMrbbcBuild.build(sources: [returns], output: File.join(dir, "returns-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe)
      raise "loop returns layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless status.success? && err.empty? && out.b == method_expected.b
      MrbbcHarness.synchronize { method_checks += 1 }
    end
  end
end
puts "SSA quoted-string scanner: #{cases.size} cases, #{checks} differential checks passed"
puts "Method loop returns: #{method_checks} differential checks passed"
