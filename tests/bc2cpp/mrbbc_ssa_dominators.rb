#!/usr/bin/env ruby
# Unchanged SSA dominator helpers, dominators and dominates?, compiled from scripts/pathb-ssa-structurize.rb. The driver
# reads a graph from stdin (a root, edges in order, and queries), gives dominators the graph as a callable object (the
# successor function), and writes the immediate dominators and the answers of dominates?. Each case runs on every value
# layout with normal and stress GC and must match CRuby's stdout and exit status; a malformed case must fail the same way.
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
methods = %i[dominators dominates?].map { |name| nodes.fetch(name) }.join("\n") + "\n"
driver = <<~'RUBY_SOURCE'
  class Graph
    def initialize
      @succ = {}
    end

    def add_edge(a, b)
      list = @succ[a]
      if list.nil?
        list = []
        @succ[a] = list
      end
      list << b
    end

    def call(n)
      list = @succ[n]
      list.nil? ? [] : list
    end
  end

  # A decimal Integer with an optional leading minus (String#to_i is not lowered).
  def parse_int(text)
    value = 0
    text.each_char { |c| value = value * 10 + (c.ord - 48) unless c == "-" }
    text.start_with?("-") ? 0 - value : value
  end

  graph = Graph.new
  root = nil
  queries = []
  $stdin.read.split("\n").each do |line|
    parts = line.split(",")
    cmd = parts[0]
    if cmd.nil?
      nil
    elsif cmd == "root"
      root = parse_int(parts[1])
    elsif cmd == "edge"
      graph.add_edge(parse_int(parts[1]), parse_int(parts[2]))
    elsif cmd == "query"
      queries << [parse_int(parts[1]), parse_int(parts[2])]
    else
      raise "unknown directive #{cmd}"
    end
  end
  idom = dominators(root, graph)
  $stdout.write(idom.inspect + "\n")
  queries.each do |a, b|
    $stdout.write(dominates?(idom, a, b).inspect + "\n")
  end
  0
RUBY_SOURCE
program = methods + driver

cases = [
  "root 0\n",
  "root 0\nedge 0 1\nedge 1 2\nedge 2 3\nquery 0 3\nquery 3 0\nquery 2 2\n",
  "root 0\nedge 0 1\nedge 0 2\nedge 1 3\nedge 2 3\nquery 0 3\nquery 1 3\nquery 2 3\nquery 3 3\n",
  "root 0\nedge 0 1\nedge 1 2\nedge 2 1\nedge 2 3\nquery 1 2\nquery 1 3\nquery 0 3\n",
  "root 0\nedge 0 0\nedge 0 1\nquery 0 0\nquery 1 0\nquery 0 1\n",
  "root 0\nedge 0 1\nedge 2 3\nquery 2 3\nquery 0 2\nquery 2 2\n",
  "root 0\nedge 0 1\nedge 5 1\nquery 0 1\nquery 5 1\nquery 1 5\n",
  "root 0\nedge 0 1\nedge 0 2\nedge 1 2\nedge 2 1\nedge 1 3\nedge 2 4\nedge 3 4\nquery 0 4\nquery 1 4\nquery 2 4\nquery 3 4\n",
  "root 0\nedge 0 1\nedge 1 0\nedge 1 2\nquery 0 2\nquery 2 0\n",
  "root 0\nedge 0 1\nedge 0 1\nedge 1 2\nquery 0 2\n",
  "root 4\nedge 4 -1\nedge -1 100\nedge 4 100\nquery 4 100\nquery -1 100\nquery 100 4\n",
  "root 0\nedge 0 1\nedge 1 2\nedge 2 3\nedge 3 1\nedge 3 4\nedge 4 3\nedge 4 5\nedge 2 5\nedge 0 5\nquery 1 5\nquery 3 5\nquery 0 4\n",
  "root 9\nedge 0 1\nquery 9 9\nquery 9 0\n",
  "",
  "root 0\n\nquery 0 0\n",
  "root 0\nedge 0 1\nedge 1\n",
  "root 0\nbogus 1 2\n",
  "query 1 2\n",
  "root 0\nedge 0 1\nedge 1 2\nedge 2 0\nedge 0 3\nedge 3 3\nquery 2 0\nquery 3 2\nquery 3 3\n",
]
random = Random.new(19_020)
60.times do
  count = random.rand(1..9)
  text = +"root #{random.rand(count)}\n"
  random.rand(0..(count * 2)).times { text << "edge #{random.rand(count)} #{random.rand(count)}\n" }
  count.times { text << "query #{random.rand(count)} #{random.rand(count)}\n" }
  cases << text
end
# The directives are comma-separated (String#split with a single space is the awk-style split, which is not lowered).
cases.map! { |text| text.tr(' ', ',') }

# The message of an uncaught error: its first stderr line without the location, as "message (Class)". The receiver of a
# NoMethodError is named differently (CRuby says "for nil", the pinned mruby "for NilClass"), so it is not compared.
def error_message(err)
  err.lines.first.to_s.chomp.sub(/\A[^\n]*?: (?=[^\n]*\(\w+\)\z)/, '').sub(/ for \S+ \(NoMethodError\)\z/, ' (NoMethodError)')
end

checks = 0
Dir.mktmpdir('mrbbc-ssa-dominators') do |dir|
  source = File.join(dir, 'dominators.rb')
  File.write(source, program)
  expected = MrbbcHarness.map(cases) do |input|
    out, err, status = MrbbcHarness.ruby(source, stdin_data: input)
    if status.success? && err.empty?
      [:ok, out.b]
    elsif status.exitstatus == 1 && out.empty? && error_message(err).match?(/\(\w+\)\z/)
      [:error, error_message(err)]
    else
      raise "dominator reference failed: #{err}"
    end
  end
  raise "valid dominator corpus unexpectedly shrank" unless expected.count { |kind, _| kind == :ok } >= 70
  MrbbcHarness.map(%w[8 4 16]) do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [source], output: File.join(dir, "dominators-#{value}"), return_status: true, value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |input, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, stdin_data: input)
        kind, result = expected[index]
        valid = if kind == :ok
                  status.success? && err.empty? && out.b == result
                else
                  status.exitstatus == 1 && out.empty? && error_message(err) == result
                end
        raise "dominators #{index} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}" unless valid
        MrbbcHarness.synchronize { checks += 1 }
      end
    end
  end
end
puts "SSA dominators: #{cases.size} cases, #{checks} differential checks passed"
