#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Checks of scripts/egraph-prune.rb (docs/notes/egraph-semantic-prune.md), run by tests/egraph-prune/run.sh.
#
# Every random e-graph is small enough (at most MAX_NODES nodes) to enumerate every subset of its e-nodes, so the
# legal extractions of Definition 1 are computed by brute force, independently of the library. For each graph:
#   1. LocalPrune keeps exactly the local-live nodes (LD = no legal extraction for the node's own class).
#   2. The full prune keeps exactly the root-live nodes, and the set of legal extractions for the root is unchanged.
#   3. The exact search agrees with brute force on every node (no unknowns at this size).
#   4. On acyclic dependency graphs, the linear RootPrune agrees with brute force.
#   5. The budget path: with a budget of 1 step, unknown nodes are kept and the legal extractions are still unchanged.
#
# Usage: ruby tests/egraph-prune/check.rb [TRIALS] [SEED]

require_relative '../../scripts/egraph-prune'
require 'set'

MAX_NODES = 9
CLASSES = 4

# Definition 1, checked directly. sel: array of nodes; x: class.
def legal_extraction?(sel, x)
  owners = sel.map(&:owner)
  return false unless owners.uniq.size == owners.size   # exactly one node per used class
  used = owners.to_set
  return false unless used.include?(x)
  return false unless sel.all? { |n| n.children.all? { |c| used.include?(c) } }

  adj = Hash.new { |h, k| h[k] = [] }
  sel.each { |n| adj[n.owner].concat(n.children) }

  # D_S acyclic: a depth-first search over all used classes, flagging a back edge (an edge to a class still open).
  cyclic = false
  state = {}
  dfs = lambda do |u|
    case state[u]
    when :open then cyclic = true
    when nil
      state[u] = :open
      adj[u].each { |v| dfs.call(v) }
      state[u] = :done
    end
  end
  used.each { |c| dfs.call(c) }
  return false if cyclic

  # Every used class reachable from x.
  reached = Set[x]
  stack = [x]
  until stack.empty?
    u = stack.pop
    adj[u].each { |v| stack << v if reached.add?(v) }
  end
  reached == used
end

# Every legal extraction for x, as sorted arrays of node ids.
def legal_extractions(nodes, x)
  result = []
  (0...(1 << nodes.size)).each do |mask|
    sel = nodes.each_index.select { |i| mask[i] == 1 }.map { |i| nodes[i] }
    result << sel.map(&:id).sort if legal_extraction?(sel, x)
  end
  result
end

def live_ids(extractions) = extractions.flatten.to_set

def random_graph(rng)
  classes = rng.rand(2..CLASSES)
  count = rng.rand(1..MAX_NODES)
  specs = Array.new(count) do
    owner = rng.rand(classes)
    kids = Array.new(rng.rand(0..2)) { rng.rand(classes) }
    [owner, kids]
  end
  [EgraphPrune.build(specs), 0]
end

def acyclic_graph?(nodes)
  EgraphPrune.acyclic_edges?(EgraphPrune.dependency_edges(nodes))
end

trials = Integer(ARGV.fetch(0, '400'))
seed = Integer(ARGV.fetch(1, '20261204'))
rng = Random.new(seed)

failures = []
stats = Hash.new(0)

trials.times do |t|
  nodes, root = random_graph(rng)
  all_classes = (nodes.map(&:owner) + nodes.flat_map(&:children) + [root]).uniq

  # Brute-force ground truth.
  root_ext = legal_extractions(nodes, root)
  root_live = live_ids(root_ext)
  local_live = Set.new
  all_classes.each do |a|
    live_here = live_ids(legal_extractions(nodes, a))
    nodes.each { |n| local_live << n.id if n.owner == a && live_here.include?(n.id) }
  end

  # 1. LocalPrune.
  g1 = EgraphPrune.local_prune(nodes)
  unless g1.map(&:id).to_set == local_live
    failures << "trial #{t}: LocalPrune kept #{g1.map(&:id)} but local-live is #{local_live.to_a.sort}"
  end

  # 2 and 3. Full prune.
  result = EgraphPrune.prune(nodes, root)
  kept_ids = result[:kept].map(&:id).to_set
  stats[:unknown] += result[:unknown].size

  unless kept_ids == root_live && result[:unknown].empty?
    failures << "trial #{t}: kept #{kept_ids.to_a.sort} but root-live is #{root_live.to_a.sort} " \
                "(unknown #{result[:unknown]})"
  end

  kept_nodes = nodes.select { |n| kept_ids.include?(n.id) }
  kept_ext = legal_extractions(kept_nodes, root)
  unless kept_ext == root_ext
    failures << "trial #{t}: legal extractions for the root changed by pruning"
  end

  # 4. Linear RootPrune on acyclic graphs.
  if acyclic_graph?(g1)
    stats[:acyclic] += 1
    linear = EgraphPrune.root_prune_acyclic(g1, root).map(&:id).to_set
    unless linear == root_live
      failures << "trial #{t}: linear RootPrune kept #{linear.to_a.sort}, root-live is #{root_live.to_a.sort}"
    end
  else
    stats[:cyclic] += 1
  end

  # 5. Budget exhausted: nothing may be removed that is root-live, and the extractions stay the same.
  tiny = EgraphPrune.prune(nodes, root, budget: 1)
  tiny_nodes = nodes.select { |n| tiny[:kept].map(&:id).include?(n.id) }
  stats[:unknown_budget] += tiny[:unknown].size
  unless root_live.subset?(tiny[:kept].map(&:id).to_set) && legal_extractions(tiny_nodes, root) == root_ext
    failures << "trial #{t}: budget-1 pruning removed a root-live node or changed the extractions"
  end

  stats[:root_live] += root_live.size
  stats[:removed] += nodes.size - kept_ids.size
  stats[:graphs] += 1
end

puts "graphs #{stats[:graphs]} (acyclic #{stats[:acyclic]}, cyclic #{stats[:cyclic]}), " \
     "e-nodes removed #{stats[:removed]}, root-live kept #{stats[:root_live]}, " \
     "unknown at budget 1: #{stats[:unknown_budget]}"

if failures.empty?
  puts 'ok   egraph-prune: every graph agrees with brute force'
  exit 0
end

failures.first(20).each { |f| puts "FAIL #{f}" }
puts "#{failures.size} failure(s)"
exit 1
