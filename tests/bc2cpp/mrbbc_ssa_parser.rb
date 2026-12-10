#!/usr/bin/env ruby
# Unchanged SSA parser and tree helper methods, compiled against the binary input contract used by file readers.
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
program = "class BadSSA < StandardError; end\n"
program += %i[space_char? quoted_end tokenize parse_tokens head show atoms all_digits? value_name?].map { |name| nodes.fetch(name) }.join("\n") + "\n"
program << <<~'RUBY_SOURCE'
  tree = parse_tokens(tokenize($stdin.read.b))
  $stdout.write("ok;#{show(tree)};")
  atoms(tree).each do |atom|
    $stdout.write("#{atom.bytesize}:#{atom};#{all_digits?(atom)};#{value_name?(atom)};")
  end
  values = [head(tree)]
  tree.each { |form| values << head(form) }
  values.each do |value|
    if value.nil?
      $stdout.write("nil;")
    else
      $stdout.write("#{value.bytesize}:#{value};")
    end
  end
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
cases.concat([')', '(', '(()', '())', 'a ) b', '((a) (b)', '(a))(',
              '(123 0 001 -1 1a %x % "123")', '() ()', '(a (b (c)))'].map(&:b))
64.times do
  text = '(root'
  depth = 1
  40.times do
    action = random.rand(4)
    if action == 0
      text << ' ('
      depth += 1
    elsif action == 1 && depth > 1
      text << ')'
      depth -= 1
    else
      text << [' atom', ' %v', ' 123', ' "quoted name"'][random.rand(4)]
    end
  end
  text << ')' * depth
  cases << text.b
end
checks = 0
Dir.mktmpdir('mrbbc-ssa-parser') do |dir|
  source = File.join(dir, 'parser.rb')
  File.write(source, program)
  reference = File.join(dir, 'reference.rb')
  File.write(reference, program)
  expected = MrbbcHarness.map(cases) do |input|
    out, err, status = MrbbcHarness.ruby(reference, stdin_data: input)
    if status.success? && err.empty?
      [:ok, out.b]
    elsif !status.success? && err.include?("(BadSSA)")
      match = err.match(/(unbalanced '[()]')/)
      raise "missing BadSSA message: #{err}" unless match
      [:error, match[1]]
    else
      raise "parser reference failed: #{err}"
    end
  end
  raise "valid parser corpus unexpectedly shrank" unless expected.count { |kind, _| kind == :ok } == 138
  MrbbcHarness.map(%w[8 4 16]) do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(dir, "parser-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |input, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, stdin_data: input)
        kind, result = expected[index]
        valid = kind == :ok ? status.success? && err.empty? && out.b == result :
          status.exitstatus == 1 && out.empty? && err.end_with?("#{result} (BadSSA)\n")
        raise "parser #{index} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless valid
        MrbbcHarness.synchronize { checks += 1 }
      end
    end
  end
end
puts "SSA parser: #{checks / 6} cases, #{checks} differential/error checks passed"
