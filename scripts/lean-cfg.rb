# What the translators to Lean share (scripts/mrustc-to-lean.rb, scripts/cpp-to-lean.rb): a function as a graph of
# blocks numbered from 0, its liveness, the blocks that become definitions of their own, and the definitions in order.
require "set"

module LeanCfg
  # The blocks that are entered again from inside themselves.
  def self.loop_heads(succ)
    heads = Set.new
    state = {}
    visit = lambda do |id|
      state[id] = :open
      succ[id].each do |s|
        if state[s] == :open
          heads << s
        elsif state[s].nil?
          visit.call(s)
        end
      end
      state[id] = :done
    end
    visit.call(0)
    heads
  end

  # The variables each block needs on entry.
  def self.liveness(reach, succ, use, defs)
    live = Hash.new { |h, k| h[k] = Set.new }
    changed = true
    while changed
      changed = false
      reach.reverse_each do |id|
        out = Set.new
        succ[id].each { |s| out.merge(live[s]) }
        now = use[id] | (out - defs[id])
        next if now == live[id]

        live[id] = now
        changed = true
      end
    end
    live
  end

  # A block entered from more than one place is a definition of its own; so is each loop header.
  def self.joins(reach, succ, heads)
    preds = Hash.new(0)
    reach.each { |id| succ[id].each { |s| preds[s] += 1 } }
    joins = reach.select { |id| id != 0 && preds[id] >= 2 }.to_set
    heads.each { |h| joins << h unless h == 0 }
    joins
  end

  def self.definition(head, body, recursive, doc = nil)
    text = +""
    text << "/-- `#{doc}` -/\n" if doc
    text << "def #{head} := do\n"
    body.each { |l| text << "  #{l}\n" }
    text << "partial_fixpoint\n" if recursive
    text
  end

  # The units (block id => [head, body lines]) in dependency order; those that call each other in a cycle go in one
  # `mutual` block. `names` is id => the name it is called by; `doc` documents unit 0.
  def self.order(units, names, doc)
    calls = units.to_h do |id, (_, body)|
      [id, units.keys.select { |o| body.any? { |l| l.match?(/(\A|[\s(])#{Regexp.escape(names[o])}(\s|\)|\z)/) } }]
    end
    index = {}
    low = {}
    stack = []
    comps = []
    counter = 0
    visit = lambda do |v|
      index[v] = low[v] = (counter += 1)
      stack << v
      calls[v].each do |w|
        if !index[w]
          visit.call(w)
          low[v] = [low[v], low[w]].min
        elsif stack.include?(w)
          low[v] = [low[v], index[w]].min
        end
      end
      next unless low[v] == index[v]

      comp = []
      loop do
        w = stack.pop
        comp << w
        break if w == v
      end
      comps << comp
    end
    units.keys.sort.reverse_each { |id| visit.call(id) unless index[id] }
    text = +""
    comps.each do |comp|
      comp = comp.sort.reverse
      recursive = comp.size > 1 || calls[comp[0]].include?(comp[0])
      text << "mutual\n" if comp.size > 1
      comp.each do |id|
        text << definition(units[id][0], units[id][1], recursive, id == 0 ? doc : nil) << (comp.size > 1 ? "" : "\n")
      end
      text << "end\n\n" if comp.size > 1
    end
    text
  end
end
