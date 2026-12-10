#!/usr/bin/env ruby
# Unchanged SSA type-zero helpers with their real Refused error paths, compiled against the binary input contract used by file readers.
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
types = File.read(File.join(root, 'scripts/pathb-ssa-structurize.rb'))[/^INT_TYPES = .*?\.freeze/m]
raise 'missing SSA scalar type list' unless types
program = "class BadSSA < StandardError; end\nclass Refused < StandardError; end\n" + types + "\n"
program += %i[space_char? quoted_end tokenize parse_tokens head show strip_const zero_of].map { |name| nodes.fetch(name) }.join("\n") + "\n"
program << <<~'RUBY_SOURCE'
  forms = parse_tokens(tokenize($stdin.read.b))
  forms.each do |type|
    base = strip_const(type)
    zero = zero_of(type)
    $stdout.write("#{show(base)};#{show(zero)};")
  end
  0
RUBY_SOURCE
# The source list is authoritative; exercise every scalar and multiple const wrappers.
scalars = types[/%w\[(.*?)\]/m, 1].split
valid = scalars.flat_map { |type| [type, "(const #{type})", "(const (const #{type}))"] }
valid.concat(['(ptr int)', '(ptr (const int))', '(const (ptr int))', '(ptr (ptr char))',
              '(ptr (struct Opaque))', '(const (const (ptr (array int 4))))'])
valid << ('(const ' * 64 + 'int' + ')' * 64)
invalid = ['void', '(const void)', '(struct Pair)', '(array int 4)', '(function int)',
           '()', '(const ())', '(const)', 'unknown', '(vector int 4)', '(const (struct Pair))']
invalid << ('(const ' * 32 + 'void' + ')' * 32)
cases = valid + invalid + [valid.join(" "), valid.reverse.join(" "), "#{valid.first} void", "#{valid.last} (struct Pair)"]
checks = 0
Dir.mktmpdir('mrbbc-ssa-types') do |dir|
  source = File.join(dir, 'types.rb')
  File.write(source, program)
  reference = File.join(dir, 'reference.rb')
  File.write(reference, program)
  expected = MrbbcHarness.map(cases) do |input|
    out, err, status = MrbbcHarness.ruby(reference, stdin_data: input)
    if status.success? && err.empty?
      [:ok, out.b]
    elsif !status.success? && err.include?("(Refused)")
      message = err[/no zero value for type .* \(Refused\)/]
      raise "missing Refused message: #{err}" unless message
      [:error, [out.b, message]]
    else
      raise "type reference failed: #{err}"
    end
  end
  raise "type corpus unexpectedly changed" unless expected.count { |kind, _| kind == :ok } == valid.size + 2
  MrbbcHarness.map(%w[8 4 16]) do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(dir, "types-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |input, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, stdin_data: input)
        kind, result = expected[index]
        matches = kind == :ok ? status.success? && err.empty? && out.b == result :
          status.exitstatus == 1 && out.b == result[0] && err.end_with?("#{result[1]}\n")
        raise "type #{index} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless matches
        MrbbcHarness.synchronize { checks += 1 }
      end
    end
  end
end
puts "SSA type helpers: #{checks / 6} cases, #{checks} differential/error checks passed"
