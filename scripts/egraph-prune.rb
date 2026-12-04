#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Lossless semantic pruning of an e-graph before extraction (Sun, Ye, Li, "Not All E-Graph Cycles Are Equal:
# Identifying Removable Cycles for Extraction", arXiv:2612.04180). Notes: docs/notes/egraph-semantic-prune.md.
#
# An e-graph is a set of e-nodes; node n belongs to class owner(n) and has child classes children(n). A legal
# extraction for class X (paper Def. 1) is a selection S of e-nodes that picks exactly one node per used class,
# whose children are all used, in which every used class is reachable from X, and whose dependency graph is acyclic.
#
#   LocalPrune: removes local-dead (LD) nodes, those in no legal extraction for their own class. Linear B-visit per
#               productive class (paper Prop. 1, Algorithm 1).
#   RootPrune:  removes root-context-dead (RCD) nodes, those locally live but in no legal extraction for the root.
#               On an acyclic dependency graph this is the linear Pretolani-style algorithm. On a cyclic one the
#               exact question is NP-hard, so an exact backtracking search with a per-query step budget is used.
#               A node whose query exhausts the budget is reported as unknown and KEPT: keeping a node never
#               removes a legal extraction, so the result stays lossless.
#
# Removing LD and RCD nodes never changes the set of legal extractions for the root (paper Sec. 3.2). Residual
# cycles, the ones that survive, are left in place.
#
# Usage:
#   ruby scripts/egraph-prune.rb GRAPH.json          # prints the result as JSON
#   GRAPH.json: {"root": 0, "nodes": [[owner, [child, child, ...]], ...]}; node ids are the positions in "nodes".

require 'json'
require 'set'

module EgraphPrune
  # id: integer, unique among the nodes of one graph. owner: class id. children: class ids (duplicates allowed).
  Node = Struct.new(:id, :owner, :children)

  # Raised by the exact search when a query exceeds its step budget.
  class Exhausted < StandardError; end

  module_function

  # Builds nodes from [[owner, [children...]], ...]; the id of a node is its position.
  def build(specs)
    specs.each_with_index.map { |(owner, children), i| Node.new(i, owner, Array(children)) }
  end

  # Classes productive without using `forbidden`: those with a node whose children are all productive. This is
  # the B-visit of the paper, with one counter per node (distinct children) so each incidence is processed once.
  def productive(nodes, forbidden: nil)
    remaining = nodes.map { |n| n.children.uniq.size }
    incident = Hash.new { |h, k| h[k] = [] }
    nodes.each_with_index { |n, i| n.children.uniq.each { |c| incident[c] << i } }
    prod = Set.new
    queue = []
    settle = lambda do |i|
      owner = nodes[i].owner
      queue << owner if owner != forbidden && prod.add?(owner)
    end
    remaining.each_with_index { |r, i| settle.call(i) if r.zero? }
    until queue.empty?
      c = queue.pop
      incident.fetch(c, []).each do |i|
        remaining[i] -= 1
        settle.call(i) if remaining[i].zero?
      end
    end
    prod
  end

  # Edges of the class dependency graph: owner -> child for every node.
  def dependency_edges(nodes)
    edges = Hash.new { |h, k| h[k] = [] }
    nodes.each { |n| edges[n.owner].concat(n.children) }
    edges
  end

  # Kahn's algorithm over a class-to-classes adjacency hash. Returns true when there is no cycle (a self-loop is a
  # cycle).
  def acyclic_edges?(edges)
    vertices = Set.new
    indegree = Hash.new(0)
    edges.each do |u, vs|
      vertices << u
      vs.each do |v|
        vertices << v
        indegree[v] += 1
      end
    end
    queue = vertices.select { |v| indegree[v].zero? }
    seen = 0
    until queue.empty?
      u = queue.pop
      seen += 1
      edges.fetch(u, []).each do |v|
        indegree[v] -= 1
        queue << v if indegree[v].zero?
      end
    end
    seen == vertices.size
  end

  # Classes reachable from `start` along `edges`, including `start`.
  def reachable(edges, start)
    seen = Set[start]
    stack = [start]
    until stack.empty?
      u = stack.pop
      edges.fetch(u, []).each { |v| stack << v if seen.add?(v) }
    end
    seen
  end

  # LocalPrune (Algorithm 1). A node n of class A is local-live iff all its children are productive when A is
  # forbidden (Prop. 1).
  def local_prune(nodes)
    prod = productive(nodes)
    by_owner = nodes.group_by(&:owner)
    kept = []
    prod.each do |a|
      pa = productive(nodes, forbidden: a)
      by_owner.fetch(a, []).each { |n| kept << n if n.children.all? { |c| pa.include?(c) } }
    end
    kept.sort_by(&:id)
  end

  # RootPrune for an acyclic dependency graph: keep the nodes whose children are productive and whose owner is
  # reachable from the root through such nodes.
  def root_prune_acyclic(nodes, root)
    prod = productive(nodes)
    return [] unless prod.include?(root)

    kept = nodes.select { |n| n.children.all? { |c| prod.include?(c) } }
    reach = reachable(dependency_edges(kept), root)
    kept.select { |n| reach.include?(n.owner) }.sort_by(&:id)
  end

  # Exact root-context liveness for a graph whose dependency graph may be cyclic.
  # Returns [live, dead, unknown]: sets of node ids. Each query "is there a legal extraction for the root that
  # contains n" gets its own step budget; a query over the budget leaves n unknown.
  class Searcher
    def initialize(nodes, root, budget)
      @root = root
      @budget = budget
      @by_owner = nodes.group_by(&:owner)
    end

    # A legal extraction for the root containing `forced` (as a list of nodes), or nil if there is none.
    # Raises Exhausted past the budget.
    def find(forced)
      @forced = forced
      @steps = 0
      sel = extend_selection({}, [@root], Set[@root])
      sel&.values
    end

    private

    def candidates(c)
      return [@forced] if c == @forced.owner

      @by_owner.fetch(c, [])
    end

    # Depth-first choice of one node per pending class. A partial selection with a cycle cannot be completed,
    # so it is cut at once. Every used class is pending until it gets a node, so the result is a legal extraction
    # (every used class is reached from the root through selected children).
    def extend_selection(sel, pending, used)
      @steps += 1
      raise Exhausted if @steps > @budget


      if pending.empty?
        return sel[@forced.owner].equal?(@forced) ? sel : nil
      end

      c = pending.last
      rest = pending[0...-1]
      candidates(c).each do |n|
        next_sel = sel.merge(c => n)
        next unless EgraphPrune.acyclic_edges?(EgraphPrune.dependency_edges(next_sel.values))

        fresh = n.children.uniq.reject { |d| used.include?(d) }
        found = extend_selection(next_sel, rest + fresh, used | fresh)
        return found if found
      end
      nil
    end
  end

  # Exact classification: the root-live nodes, the RCD nodes, and the unknown ones (budget exhausted).
  def exact_root_liveness(nodes, root, budget: 10_000)
    searcher = Searcher.new(nodes, root, budget)
    live = Set.new
    dead = Set.new
    unknown = Set.new
    nodes.each do |n|
      next if live.include?(n.id) || dead.include?(n.id) || unknown.include?(n.id)

      begin
        witness = searcher.find(n)
      rescue Exhausted
        unknown << n.id
        next
      end
      if witness
        witness.each { |m| live << m.id }
      else
        dead << n.id
      end
    end
    [live, dead, unknown]
  end

  # Full pruning. Returns a hash:
  #   kept:       nodes that remain (root-live, or unknown)
  #   local_dead: ids removed by LocalPrune
  #   root_dead:  ids removed by RootPrune (RCD)
  #   unknown:    ids kept because the exact search ran out of budget (cyclic case only)
  #   acyclic:    whether the dependency graph after LocalPrune is acyclic
  def prune(nodes, root, budget: 10_000)
    g1 = local_prune(nodes)
    local_dead = (nodes.map(&:id) - g1.map(&:id)).sort
    acyclic = acyclic_edges?(dependency_edges(g1))
    unknown = []
    if acyclic
      g2 = root_prune_acyclic(g1, root)
    else
      _live, dead, unk = exact_root_liveness(g1, root, budget: budget)
      g2 = g1.reject { |n| dead.include?(n.id) }
      unknown = unk.sort
    end
    {
      kept: g2.sort_by(&:id),
      local_dead: local_dead,
      root_dead: (g1.map(&:id) - g2.map(&:id)).sort,
      unknown: unknown,
      acyclic: acyclic
    }
  end

end

def egraph_prune_cli(argv)
  path = argv.fetch(0) { abort 'usage: ruby scripts/egraph-prune.rb GRAPH.json' }
  data = JSON.parse(File.read(path))
  nodes = EgraphPrune.build(data.fetch('nodes'))
  result = EgraphPrune.prune(nodes, data.fetch('root'))
  out = result.merge(kept: result[:kept].map(&:id))
  puts JSON.pretty_generate(out)
end

egraph_prune_cli(ARGV) if $PROGRAM_NAME == __FILE__
