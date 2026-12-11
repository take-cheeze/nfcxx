#!/usr/bin/env ruby
# Unchanged SSA block phi/terminator methods in a minimal block-storage harness, compiled against the binary input contract used by file readers.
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
program += %i[space_char? quoted_end tokenize parse_tokens head show].map { |name| nodes.fetch(name) }.join("\n") + "\n"
# Only the storage adapter is synthetic; the methods under test are source-extracted unchanged.
program << "class SsaFn\n  def initialize(statements)\n    @blocks = {0 => statements}\n  end\n"
program << %i[phis_of terminator].map { |name| nodes.fetch(name) }.join("\n") + "\nend\n"
program << <<~'RUBY_SOURCE'
  forms = parse_tokens(tokenize($stdin.read.b))
  fn = SsaFn.new(forms)
  $stdout.write("#{show(fn.phis_of(0))};#{show(fn.terminator(0))};#{show(forms.drop(1))};")
  0
RUBY_SOURCE
cases = ['', '(return)', '(br 1)', '(phi %0 int (1 %a) (2 %b)) (return %0)',
         '(let %0 int (const int 0)) (phi %1 int (0 %0)) (br 2)',
         '(phi %0 int) (phi %1 int) (condbr %0 1 2)',
         '(other (phi %nested int)) (return)', 'phi (phi %real int) "phi"',
         '(phi %0 int) (switch %0 (case 1 2) (default 3))']
random = Random.new(19_012)
64.times do
  forms = Array.new(random.rand(0..32)) do |i|
    ["(phi %#{i} int (0 %a) (1 %b))", "(let %#{i} int (const int #{i}))",
     '(store int $slot %a)', '(other (phi %nested int))'][random.rand(4)]
  end
  forms << ['(return)', '(br 1)', '(condbr %a 1 2)'][random.rand(3)]
  cases << forms.join(' ')
end
checks = 0
Dir.mktmpdir('mrbbc-ssa-blocks') do |dir|
  source = File.join(dir, 'blocks.rb')
  File.write(source, program)
  reference = File.join(dir, 'reference.rb')
  File.write(reference, program)
  expected = MrbbcHarness.map(cases) do |input|
    out, err, status = MrbbcHarness.ruby(reference, stdin_data: input)
    raise "block reference failed: #{err}" unless status.success? && err.empty?
    out.b
  end
  MrbbcHarness.map(%w[8 4 16]) do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(dir, "blocks-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |input, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, stdin_data: input)
        raise "block #{index} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless status.success? && err.empty? && out.b == expected[index]
        MrbbcHarness.synchronize { checks += 1 }
      end
    end
  end
end
puts "SSA block methods: #{checks / 6} cases, #{checks} differential checks passed"
