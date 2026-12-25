#!/usr/bin/env ruby
# Path B to Veryl (prototype, docs/notes/veryl-hls.md): one function of a stage 2 IR module becomes a state machine.
# The IR is first put in SSA form (scripts/pathb-ssa.rb). Operations are wires, so dependent ones chain within a cycle;
# phi values and loaded data are registers. A state lasts until it needs a RAM port a second time, data it has only just
# asked for, or a register that changes at the clock edge. Innermost straight-line loops that touch each memory once are
# pipelined, one iteration a cycle (--no-pipeline: not). A pointer parameter is a memory port:
# synchronous RAM of --depth elements (ARRAY=N: another size for that parameter) outside the module, read data one cycle after the address. An index outside it
# raises o_error.
# Anything not handled is refused (exit 3), never dropped.
# In a pipeline a product of two variables gets registers around the multiplier (--mult-registers): 1 after it, 2 (the
# default) before it as well, 0 none.
# For several iterations at once: --unroll=N writes out each innermost loop that always runs the same number of times, at
# most N, and --lanes=ARRAY=N makes the port of ARRAY N elements wide (N a power of two that divides its depth). A pipeline
# can then use up to N elements an iteration if they are in one row, elements r*N to r*N+N-1, and at a constant distance
# from each other. A group that is not in one row raises o_error, as an index outside the array does.
# A pipelined loop that is all another loop does between two pure parts becomes one loop with it (--no-flatten: not), so
# that a nest runs one innermost iteration a cycle without draining in between: what followed the inner loop is done in
# its last iteration, and a load or store there only then. Several accesses to one memory there are in different stages of
# the pipeline; the inner loop then has to run a known number of times that is more than the stages between them.
# The first line of the output has a floor for the cycles of a run: every load and store takes its memory's port for a
# cycle, so the memory with the most rows accessed gives it. It is counted by running the function's control flow, with
# --assume=ARG=N,... for scalar arguments; there is none if a branch depends on anything else.
#   scripts/pathb-veryl-emit.rb --top=NAME --depth=N[,ARRAY=N...] [--module=NAME] [--no-pipeline] [--mult-registers=N]
#     [--unroll=N] [--lanes=ARRAY=N,...] [--no-flatten] [--assume=ARG=N,...] FILE.ir > kernel.veryl
require "rbconfig"

def refuse(why)
  warn "refused: #{why}"
  exit 3
end

opts = {}
file = nil
ARGV.each do |arg|
  if arg == "--no-pipeline" then opts["no-pipeline"] = true
  elsif arg == "--no-flatten" then opts["no-flatten"] = true
  elsif arg =~ /\A--(top|depth|module|mult-registers|unroll|lanes|assume|keep)=(.+)\z/ then opts[$1] = $2
  else file = arg
  end
end
abort "usage: pathb-veryl-emit.rb --top=NAME --depth=N [--module=NAME] [--no-pipeline] [--mult-registers=0|1|2] [--unroll=N] [--lanes=ARRAY=N,...] [--no-flatten] [--assume=ARG=N,...] FILE.ir" unless file && opts["top"] && opts["depth"]
mult_registers = Integer(opts.fetch("mult-registers", "2"))
abort "--mult-registers is 0, 1 or 2" unless (0..2).cover?(mult_registers)
default_depth = nil
depth_of = {}
opts["depth"].split(",").each do |part|
  name, n = part.include?("=") ? part.split("=", 2) : [nil, part]
  name ? depth_of[name] = Integer(n) : default_depth = Integer(n)
end
abort "--depth must be at least 2" if [default_depth, *depth_of.values].compact.any? { |n| n < 2 }

lanes_of = opts.fetch("lanes", "").split(",").to_h { |part| part =~ /\A(\w+)=(\d+)\z/ ? [$1, $2.to_i] : abort("--lanes is ARRAY=N,...") }
abort "--lanes: a power of two, at least 2" unless lanes_of.values.all? { |n| n >= 2 && n & (n - 1) == 0 }
unroll = Integer(opts.fetch("unroll", "0"))
assumed = opts.fetch("assume", "").split(",").to_h { |part| part =~ /\A(\w+)=(-?\d+)\z/ ? [$1, $2.to_i] : abort("--assume is ARG=N,...") }
kept = opts.fetch("keep", "").split(",") # --keep=LABEL,..., which this script gives itself: loops not to flatten

text = IO.popen([{ "PATHB_SSA_NO_THREADING" => "1" }, RbConfig.ruby, "#{__dir__}/pathb-ssa.rb", file], &:read)
abort "pathb-veryl-emit: pathb-ssa.rb failed" unless $?.success?
tokens = text.scan(/\(|\)|[$@&]?"(?:\\.|[^"\\])*"|[^\s()]+/)
read = lambda do
  t = tokens.shift
  next t unless t == "("
  list = []
  list << read.call until tokens.first == ")"
  tokens.shift
  list
end
forms = []
forms << read.call until tokens.empty?
fn = forms.find { |x| x.is_a?(Array) && x[0] == "ssa-function" && x[1] == "\"#{opts["top"]}\"" }
refuse "no function #{opts["top"]} in SSA form" unless fn

WIDTHS = { "bool" => [1, false], "char" => [8, true], "signed_char" => [8, true], "unsigned_char" => [8, false],
           "short" => [16, true], "unsigned_short" => [16, false], "int" => [32, true], "unsigned_int" => [32, false],
           "long" => [64, true], "unsigned_long" => [64, false] }.freeze
strip = ->(t) { t.is_a?(Array) && %w[const restrict].include?(t[0]) ? strip.call(t[1]) : t }
int_type = ->(t) { WIDTHS[strip.call(t)] or refuse("type #{t.inspect}") }

values = {}   # "%3" => [name, width, signed]
pointers = {} # "%0" => [port name, element type]
scalars = []
depths = {}   # port name => elements
params = fn.find { |x| x.is_a?(Array) && x[0] == "params" }.drop(1)
params.each do |p|
  refuse "parameter #{p.inspect}" unless p[0] == "param"
  reg, name, type = p[1], p[2][1..-2], strip.call(p[3])
  if type.is_a?(Array) && type[0] == "ptr"
    pointers[reg] = [name, int_type.call(type[1])]
    depths[name] = depth_of.fetch(name, default_depth) or abort "no --depth for #{name}"
  else
    w, s = int_type.call(type)
    values[reg] = ["i_#{name}", w, s]
    scalars << [name, w]
  end
end
ret = fn.find { |x| x.is_a?(Array) && x[0] == "ret" && x.size == 2 }[1]
ret_width = ret == "void" ? 0 : int_type.call(ret)[0]
{ "depth" => depth_of, "lanes" => lanes_of }.each do |option, given|
  unknown = given.keys - depths.keys
  abort "--#{option} names no pointer parameter: #{unknown.join(', ')}" unless unknown.empty?
end
lanes = depths.to_h { |name, _| [name, lanes_of.fetch(name, 1)] }
lanes.each { |name, n| abort "--lanes=#{name}=#{n} needs a depth of two rows or more, all of them full" if depths[name] % n != 0 || depths[name] / n < 2 }
column_bits = lanes.transform_values { |n| (n - 1).bit_length }
abits = depths.to_h { |name, n| [name, (n / lanes[name] - 1).bit_length] } # of the row
refuse "a local that stays in memory" if fn.any? { |x| x.is_a?(Array) && x[0] == "slot" }
blocks = fn.select { |x| x.is_a?(Array) && x[0] == "bb" }.to_h { |x| [x[1], x.drop(2)] }

# If-conversion: a branch whose arms only compute (what `&&` and `?:` leave) becomes muxes in one block, so it costs no
# cycle and a loop around it stays straight-line.
successors = lambda do |label|
  t = blocks[label].last
  t[0] == "br" ? [t[1]] : t[0] == "condbr" ? [t[2], t[3]] : []
end
loop do
  preds = Hash.new { |h, k| h[k] = [] }
  blocks.each_key { |l| successors.call(l).each { |to| preds[to] << l } }
  pure = lambda do |l, from|
    preds[l] == [from] && blocks[l][-1][0] == "br" &&
      blocks[l][0...-1].all? { |i| i[0] == "let" && i[3][0] != "load" }
  end
  found = blocks.keys.filter_map do |b|
    t = blocks[b].last
    next unless t[0] == "condbr" && t[2] != t[3]
    arms = [t[2], t[3]]
    joins = arms.map { |a| pure.call(a, b) ? blocks[a][-1][1] : nil }
    join = if joins[0] && joins[0] == joins[1] then joins[0]
           elsif joins[0] == arms[1] then arms[1]
           elsif joins[1] == arms[0] then arms[0]
           end
    next unless join && join != b
    from = arms.map { |a| a == join ? b : a } # the predecessor of the join on each side
    next unless preds[join].sort == from.sort
    [b, t[1], arms, join, from]
  end.first
  break unless found
  b, cond, arms, join, from = found
  body = blocks[b][0...-1]
  arms.each { |a| body += blocks.delete(a)[0...-1] unless a == join }
  blocks.delete(join).each do |i|
    if i[0] == "phi"
      pick = from.map { |f| i.drop(3).find { |x| x[0] == f }[1] }
      body << ["let", i[1], i[2], ["select", cond, *pick]]
    else
      body << i
    end
  end
  blocks[b] = body
  blocks.each_value do |instrs|
    instrs.each { |i| i.drop(3).each { |x| x[0] = b if x[0] == join } if i[0] == "phi" }
  end
end

# The body of the loop with header `head`, if that is one path of blocks: [blocks, exit, whether the condition ends it].
loop_at = lambda do |head, pred_count|
  term = blocks[head].last
  next unless term[0] == "condbr"
  found = nil
  [[term[2], term[3], false], [term[3], term[2], true]].each do |first_block, other, neg|
    path = []
    l = first_block
    while l != head && !path.include?(l) && pred_count[l] == 1 && blocks[l].last[0] == "br" && blocks[l].none? { |i| i[0] == "phi" }
      path << l
      l = blocks[l].last[1]
    end
    found = [path, other, neg] if l == head && !path.empty?
  end
  found
end
count_preds = lambda do
  count = Hash.new(0)
  blocks.each_key { |l| successors.call(l).each { |to| count[to] += 1 } }
  count
end
constant = ->(o) { o.is_a?(Array) && o[0] == "const" }
number_of = ->(o) { o[2] == "true" ? 1 : o[2] == "false" ? 0 : Integer(o[2]) }
substitute = ->(x, env) { x.is_a?(Array) ? x.map { |y| substitute.call(y, env) } : env.fetch(x, x) }

# The floor: run the function with every loaded value unknown and count the accesses to each memory.
FOLD = { "wadd" => :+, "wsub" => :-, "wmul" => :*, "and" => :&, "or" => :|, "xor" => :^, "eq" => :==, "ne" => :!=,
         "lt.s" => :<, "lt.u" => :<, "le.s" => :<=, "le.u" => :<=, "cshl" => :<<, "cshr" => :>> }.freeze
# The value of a "let", if that takes no hardware: a constant or another value.
fold = lambda do |type, rv|
  next rv if rv.is_a?(String) || constant.call(rv)
  op = rv[0]
  a, b = rv[2], rv[3]
  as_type = lambda do |v|
    next ["const", type, v == 0 ? "false" : "true"] if strip.call(type) == "bool"
    w, signed = int_type.call(type)
    v &= (1 << w) - 1
    ["const", type, (signed && v[w - 1] == 1 ? v - (1 << w) : v).to_s]
  end
  if op == "wadd" && constant.call(b) && number_of.call(b) == 0 then a
  elsif op == "wadd" && constant.call(a) && number_of.call(a) == 0 then b
  elsif op == "iconv" && constant.call(a) then as_type.call(number_of.call(a))
  elsif FOLD[op] && constant.call(a) && constant.call(b)
    x, y = number_of.call(a), number_of.call(b)
    w = int_type.call(rv[1])[0]
    x, y = x & ((1 << w) - 1), y & ((1 << w) - 1) if op.end_with?(".u")
    next if op.start_with?("csh") && !(0...w).cover?(y) # not this script's to decide
    v = x.send(FOLD[op], y)
    as_type.call(v == true ? 1 : v == false ? 0 : v)
  end
end
floor = begin
  known = scalars.to_h { |name, _| ["i_#{name}", assumed[name]] }
  env = values.to_h { |reg, (name, _)| [reg, known[name]] }
  based = pointers.keys.to_h { |reg| [reg, reg] }
  counts = Hash.new(0)
  wrap = lambda do |type, v|
    next (v == true || (v != false && v != 0)) ? 1 : 0 if strip.call(type) == "bool"
    v = v == true ? 1 : v == false ? 0 : v
    w, signed = int_type.call(type)
    v &= (1 << w) - 1
    signed && v[w - 1] == 1 ? v - (1 << w) : v
  end
  value = ->(o) { constant.call(o) ? number_of.call(o) : env[o] }
  at = blocks.keys.first
  from = nil
  steps = 0
  catch(:unknown) do
    loop do
      instrs = blocks.fetch(at)
      throw :unknown if (steps += instrs.size) > 5_000_000
      instrs.select { |i| i[0] == "phi" }.map { |i| [i, value.call(i.drop(3).find { |x| x[0] == from }[1])] }.each do |i, v|
        env[i[1]] = v && wrap.call(i[2], v)
      end
      instrs.each do |i|
        case i[0]
        when "let"
          type, rv = i[2], i[3]
          op, of, a, b = rv.is_a?(Array) ? rv : nil
          if strip.call(type).is_a?(Array) # a pointer
            based[i[1]] = based[rv.is_a?(String) ? rv : rv[op == "index" ? 1 : 2]]
            next
          end
          if op == "load"
            throw :unknown unless based[a]
            counts[based[a]] += 1
            next env[i[1]] = nil
          end
          x, y = value.call(rv.is_a?(String) || op == "const" ? rv : a), (value.call(b) if b)
          unsigned = ->(v) { v & ((1 << int_type.call(of)[0]) - 1) }
          result = if rv.is_a?(String) || op == "const" || op == "iconv" then x
                   elsif op == "select" then (c = value.call(rv[1])) && value.call(c == 1 ? rv[2] : rv[3])
                   elsif x.nil? || (b && y.nil?) then nil
                   elsif op == "not" then ~x
                   elsif op == "wneg" then -x
                   elsif op.end_with?(".u") then unsigned.call(x).send(FOLD.fetch(op), unsigned.call(y))
                   elsif FOLD[op] then x.send(FOLD[op], y)
                   end
          env[i[1]] = result.nil? ? nil : wrap.call(type, result)
        when "store"
          throw :unknown unless based[i[2]]
          counts[based[i[2]]] += 1
        when "br" then from, at = at, i[1]
        when "condbr"
          c = value.call(i[1])
          throw :unknown if c.nil?
          from, at = at, i[c == 1 ? 2 : 3]
        when "ret"
          rows = counts.map { |reg, n| [pointers[reg][0], n, (n + lanes[pointers[reg][0]] - 1) / lanes[pointers[reg][0]]] }
          throw :unknown, rows.max_by { |_, _, cycles| cycles } || ["", 0, 0]
        end
      end
    end
  end
end

# --unroll: a loop whose condition is known in every iteration becomes its iterations one after another.
copies = 0
if unroll > 0
  pred_count = count_preds.call
  innermost = blocks.keys.select { |head| loop_at.call(head, pred_count) } # not the loops around those
  innermost.each do |head|
    chain, exit_to, negate = loop_at.call(head, pred_count)
    term = blocks[head].last
    phis, header = blocks[head][0...-1].partition { |i| i[0] == "phi" }
    next unless phis.all? { |i| i.size == 5 }
    body = chain.flat_map { |l| blocks[l][0...-1] }
    env = phis.to_h { |i| [i[1], i.drop(3).find { |x| x[0] != chain.last }[1]] }
    out = []
    names = copies
    issue = lambda do |instrs|
      instrs.each do |i|
        i = substitute.call(i, env.reject { |k, _| k == i[1] && i[0] == "let" })
        next out << i unless i[0] == "let"
        value = fold.call(i[2], i[3])
        next env[i[1]] = value if value
        env[i[1]] = "%u#{names += 1}"
        out << ["let", env[i[1]], *i.drop(2)]
      end
    end
    done = (0..unroll).any? do |trip|
      issue.call(header)
      cond = substitute.call(term[1], env)
      break false unless constant.call(cond)
      next true if (number_of.call(cond) == 1) == negate
      break false if trip == unroll
      issue.call(body)
      env = env.merge(phis.to_h { |i| [i[1], substitute.call(i.drop(3).find { |x| x[0] == chain.last }[1], env)] })
      false
    end
    next unless done
    copies = names
    chain.each { |l| blocks.delete(l) }
    blocks[head] = [*out, ["br", exit_to]]
    blocks.each { |l, instrs| blocks[l] = substitute.call(instrs, env) unless l == head }
  end
end

# What a loop adds to a running sum in one iteration is added up first, as a balanced tree, so that only one addition
# depends on the iteration before. `sums` are the ones with a register after them. Additions wrap around, so their order does not matter.
sums = []
if unroll > 0
  uses = Hash.new(0)
  count_uses = ->(x) { x.is_a?(Array) ? x.each { |y| count_uses.call(y) } : uses[x] += 1 }
  blocks.each_value { |instrs| instrs.each { |i| count_uses.call(i[0] == "let" ? i.drop(3) : i[0] == "phi" ? i.drop(3) : i) } }
  pred_count = count_preds.call
  blocks.each_key do |head|
    chain, = loop_at.call(head, pred_count)
    next unless chain
    made_in = chain.flat_map { |l| blocks[l].select { |i| i[0] == "let" }.map { |i| [i[1], [l, i]] } }.to_h
    blocks[head].select { |i| i[0] == "phi" }.each do |phi|
      total = phi.drop(3).find { |x| x[0] == chain.last }[1]
      next unless total.is_a?(String) && made_in.key?(total)
      inner = []
      leaves = lambda do |o|
        _, let = made_in[o] if o.is_a?(String)
        next [o] unless let && let[3][0] == "wadd" && let[2] == phi[2] && (o == total || uses[o] == 1)
        inner << o unless o == total
        leaves.call(let[3][2]) + leaves.call(let[3][3])
      end
      terms = leaves.call(total)
      next unless terms.count(phi[1]) == 1 && terms.size > 2
      terms.delete(phi[1])
      at, let = made_in[total]
      added = []
      (1..).each do |level|
        break if terms.size == 1
        terms = terms.each_slice(2).map do |a, b|
          next a unless b
          added << ["let", "%u#{copies += 1}", phi[2], [*let[3][0, 2], a, b]]
          added.last[1]
        end
        sums.concat(terms) if level.even? || terms.size == 1 # a register after every two additions
      end
      sums.uniq!
      chain.each { |l| blocks[l].reject! { |i| i[0] == "let" && inner.include?(i[1]) } }
      place = blocks[at].index { |i| i[0] == "let" && i[1] == total }
      blocks[at][place, 1] = [*added, ["let", total, phi[2], [*let[3][0, 2], phi[1], terms[0]]]]
    end
  end
end

# Flattening. The loop at `head` is all that the loop at `outer` does, between parts that only compute (and store, after
# it). Then `outer` becomes the one loop: an iteration is an inner one, and when that was the inner loop's last it also
# does what followed it, steps the outer values and starts the inner ones again. If the inner loop may run no times, or
# fewer than what follows it needs, the loop has idle iterations: the inner condition guards what an iteration loads,
# stores and changes.
flattened = []
guard_of = {} # load => the value that says whether its iteration does it
period = {}   # such a value => it holds in one iteration of this many, if that is known
unless opts["no-pipeline"] || opts["no-flatten"]
  based = pointers.keys.to_h { |reg| [reg, reg] }
  blocks.each_value { |instrs| instrs.each { |i| based[i[1]] = based[i[3][1]] if i[0] == "let" && i[3][0] == "index" } }
  marker = ->(i) { %w[loc likely unlikely].include?(i[0]) }
  pure = ->(i) { marker.call(i) || (i[0] == "let" && i[3][0] != "load") }
  step = lambda do
    pred_count = count_preds.call
    preds = Hash.new { |h, k| h[k] = [] }
    blocks.each_key { |l| successors.call(l).each { |to| preds[to] << l } }
    straight = ->(l) { pred_count[l] == 1 && blocks[l].last[0] == "br" && blocks[l].none? { |i| i[0] == "phi" } }
    path_from = lambda do |l, stop|
      path = []
      while l != stop && straight.call(l) && !path.include?(l)
        path << l
        l = blocks[l].last[1]
      end
      [path, l]
    end
    blocks.keys.any? do |head|
      chain, exit_to, negate = loop_at.call(head, pred_count)
      next false unless chain
      after, outer = path_from.call(exit_to, head)
      oterm = blocks[outer].last
      next false if after.empty? || outer == head || oterm[0] != "condbr" || oterm[2] == oterm[3] || kept.include?(outer)
      before = [oterm[2], oterm[3]].map { |to| path_from.call(to, head) }.find { |_, to| to == head }&.first
      next false unless before
      entry, latch = before.last || outer, after.last
      next false unless preds[head].sort == [entry, chain.last].sort && preds[outer].include?(latch)
      ophis, olets = blocks[outer][0...-1].partition { |i| i[0] == "phi" }
      iphis, ilets = blocks[head][0...-1].partition { |i| i[0] == "phi" }
      pre, body, post = [before, chain, after].map { |ls| ls.flat_map { |l| blocks[l][0...-1] } }
      next false unless (olets + ilets + pre).all?(&pure)
      next false unless iphis.all? { |i| i.size == 5 } && ophis.all? { |i| i.drop(3).count { |x| x[0] == latch } == 1 }
      inits = iphis.to_h { |i| [i[1], i.drop(3).find { |x| x[0] == entry }[1]] }
      carried = ophis.map { |i| i[1] } # an inner value may start as one of the outer loop's
      next false unless inits.values.all? { |o| constant.call(o) || carried.include?(o) }
      # What is known in the outer loop's body: a counter from a constant up to a constant is between them.
      made = (olets + after.flat_map { |l| blocks[l] }).select { |i| i[0] == "let" }.to_h { |i| [i[1], i[3]] }
      between = ophis.filter_map do |i|
        from = i.drop(3).reject { |x| x[0] == latch }.map { |x| x[1] }
        to, test = made[i.drop(3).find { |x| x[0] == latch }[1]], made[oterm[1]]
        next unless from.all?(&constant) && to.is_a?(Array) && to[0] == "wadd" && to[2] == i[1] && constant.call(to[3]) && number_of.call(to[3]) > 0
        next unless test.is_a?(Array) && test[0] == "lt.s" && test[2] == i[1] && constant.call(test[3]) && oterm[2] == (before.first || head)
        [i[1], [from.map(&number_of).min, number_of.call(test[3]) - 1]]
      end.to_h
      range = ->(o) { constant.call(o) ? [number_of.call(o)] * 2 : between[o] }
      decide = lambda do |type, rv|
        known = fold.call(type, rv)
        next known if known
        if rv[0] == "select" && constant.call(rv[1]) then rv[number_of.call(rv[1]) == 1 ? 2 : 3]
        elsif %w[lt.s le.s].include?(rv[0]) && (a = range.call(rv[2])) && (b = range.call(rv[3]))
          strict = rv[0] == "lt.s"
          if strict ? a[1] < b[0] : a[1] <= b[0] then ["const", "bool", "true"]
          elsif strict ? a[0] >= b[1] : a[0] > b[1] then ["const", "bool", "false"]
          end
        end
      end
      env = inits.dup
      ilets.each do |i|
        next if marker.call(i)
        known = decide.call(i[2], substitute.call(i[3], env))
        env[i[1]] = known if known
      end
      first = substitute.call(blocks[head].last[1], env)
      runs = constant.call(first) && (number_of.call(first) == 1) != negate # at least once each time
      touched = ->(instrs) { instrs.filter_map { |i| i[0] == "store" ? based[i[2]] || :other : (based[i[3][2]] || :other if i[0] == "let" && i[3][0] == "load") } }
      next false unless (touched.call(post) & [*touched.call(body), :other]).empty?
      # How often the inner loop runs, if that is the same each time.
      nexts = iphis.to_h { |i| [i[1], i.drop(3).find { |x| x[0] == chain.last }[1]] }
      now = inits.select { |_, o| constant.call(o) }
      trips = (0..100_000).each do |count|
        env = now.dup
        learn = ->(i) { (known = decide.call(i[2], substitute.call(i[3], env))) && env[i[1]] = known unless i[0] != "let" }
        ilets.each(&learn)
        test = substitute.call(blocks[head].last[1], env)
        break unless constant.call(test)
        break count if (number_of.call(test) == 1) == negate
        body.each(&learn)
        now = nexts.transform_values { |o| substitute.call(o, env) }.select { |_, o| constant.call(o) }
      end
      trips = nil unless trips.is_a?(Integer)
      serial = post.any? { |i| i[0] == "let" && i[3][0] == "load" } || touched.call(post).uniq.size != touched.call(post).size
      next false if serial && trips.nil?
      need = serial ? touched.call(post).tally.values.max : 1 # iterations before what follows the loop
      idle = !runs || (serial && trips < need)

      fresh = ->() { "%f#{copies += 1}" }
      # If the inner loop is a flattened one whose condition reads only values that change when `rarely` holds (in the
      # last iteration of a loop inside it), the condition holds until then: it is tested on what they change to, at
      # the same time as `rarely` and not after it.
      header = ilets.reject(&marker).to_h { |i| [i[1], i[3]] }
      read = lambda do |o|
        next [] unless o.is_a?(String)
        header.key?(o) ? header[o].flatten.flat_map { |x| read.call(x) }.uniq : (nexts.key?(o) ? [o] : [])
      end
      counters = read.call(blocks[head].last[1])
      made = body.select { |i| i[0] == "let" }.to_h { |i| [i[1], i[3]] }
      changes = counters.map { |o| (rv = made[nexts[o]]).is_a?(Array) && rv[0] == "select" && rv[3] == o ? rv : nil }
      rarely = !idle && changes.all? && changes.map { |rv| rv[1] }.uniq.size == 1 ? changes[0][1] : nil
      # An idle iteration: `live` says whether it is one of the inner loop's.
      live_lets = []
      # After an idle iteration the inner condition still fails, so it only needs testing after one of the loop's, on what
      # that changes the values to. `after_live` are those, unless something else reads the inner header's values.
      after_live = nexts if idle && ((post + ophis).flatten & header.keys).empty?
      if idle
        cond = blocks[head].last[1]
        live = negate ? fresh.call : cond
        live_lets << ["let", live, "bool", ["not", "bool", cond]] if negate
        both = lambda do |guard|
          next live unless guard
          body_lets = ["let", fresh.call, "bool", ["and", "bool", guard, live]]
          live_lets << body_lets
          body_lets[1]
        end
        body = body.map do |i|
          next [*i.take(4), both.call(i[4])] if i[0] == "store"
          guard_of[i[1]] = both.call(guard_of[i[1]]) if i[0] == "let" && i[3].is_a?(Array) && i[3][0] == "load"
          i
        end
        kept_values = iphis.map { |i| ["let", fresh.call, i[2], ["select", live, nexts[i[1]], i[1]]] }
        nexts = iphis.zip(kept_values).to_h { |i, k| [i[1], k[1]] }
      end
      env = (after_live || nexts).dup
      counters.zip(changes) { |o, rv| env[o] = rv[2] } if rarely
      # The inner condition holds in an iteration that runs, and so does each `p < K` that it is the "and" of. Then p + c
      # does not wrap around, and a comparison of it is one of p, which does not wait for the addition.
      holds = lambda do |o|
        rv = header[o]
        next [] unless rv.is_a?(Array)
        if rv[0] == "lt.s" && constant.call(rv[3]) then [[rv[2], number_of.call(rv[3])]]
        elsif rv[0] == "and" then holds.call(rv[2]) + holds.call(rv[3])
        elsif rv[0] == "select" && constant.call(off = header.fetch(rv[3], rv[3])) && number_of.call(off) == 0
          holds.call(rv[1]) + holds.call(rv[2])
        else []
        end
      end
      below = negate || (idle && !after_live) ? {} : holds.call(blocks[head].last[1]).to_h
      everywhere = blocks.values.flatten(1).select { |i| i[0] == "let" }.to_h { |i| [i[1], i[3]] }
      sooner = lambda do |rv|
        next rv unless %w[lt.s le.s].include?(rv[0]) && rv[2].is_a?(String)
        sum = everywhere[rv[2]]
        next rv unless sum.is_a?(Array) && sum[0] == "wadd" && constant.call(sum[3]) && strip.call(sum[1]) == "int" && strip.call(rv[1]) == "int"
        from, by = sum[2], number_of.call(sum[3])
        next rv unless below.key?(from) && by > 0 && below[from] + by < 2**31
        if constant.call(rv[3]) && number_of.call(rv[3]) - by > -2**31 then [rv[0], rv[1], from, ["const", "int", (number_of.call(rv[3]) - by).to_s]]
        elsif rv[0] == "le.s" && by == 1 then ["lt.s", rv[1], from, rv[3]]
        else rv
        end
      end
      again = ilets.reject(&marker).map do |i| # the inner header after this iteration
        rv = sooner.call(substitute.call(i[3], env))
        ["let", env[i[1]] = fresh.call, i[2], rv]
      end
      going = substitute.call(blocks[head].last[1], env)
      last = fresh.call
      if after_live
        again << ["let", (goes_on = fresh.call), "bool", going]
        again << ["let", (goes_on = fresh.call), "bool", ["not", "bool", goes_on]] if negate
        again << ["let", (more = fresh.call), "bool", ["and", "bool", live, goes_on]]
        going = negate ? ["not", "bool", more] : more
        env = nexts.dup
      end
      stops = negate ? going : ["not", "bool", going]
      if rarely
        again << ["let", (stops_now = fresh.call), "bool", stops]
        stops = ["and", "bool", rarely, stops_now]
      end
      counter = nil
      if idle && need > 1 # the iterations so far, so that the last is not before the need-th
        counter = [fresh.call, fresh.call] # in this iteration, in the next
        again << ["let", (early = fresh.call), "bool", ["lt.s", "int", counter[0], ["const", "int", (need - 1).to_s]]]
        again << ["let", (late = fresh.call), "bool", ["not", "bool", early]]
        again << ["let", (stops_now = fresh.call), "bool", stops]
        again << ["let", (both_done = fresh.call), "bool", ["and", "bool", stops_now, late]]
        stops = both_done
        again << ["let", (up = fresh.call), "int", ["wadd", "int", counter[0], ["const", "int", "1"]]]
        again << ["let", counter[1], "int", ["select", last, ["const", "int", "0"], up]]
      end
      again << ["let", last, "bool", stops]
      again.push(again.delete(again.find { |i| i[1] == counter[1] })) if counter
      period[last] = idle && trips ? [trips, need].max : trips
      # Before the loops were one, what followed the inner loop read its values from registers. Loads there that wait for
      # each other make a long path, so they get such a register again.
      if serial
        nexts.each do |o, to|
          next unless to.is_a?(String) && post.flatten.include?(o)
          from = env.fetch(o, to)
          again << ["let", env[o] = fresh.call, iphis.find { |i| i[1] == o }[2], from]
          sums << env[o]
        end
      end
      post = post.map do |i|
        next i if marker.call(i)
        guard_of[i[1]] = last if i[0] == "let" && i[3][0] == "load"
        i[0] == "store" ? [*substitute.call(i, env), last] : substitute.call(i, env)
      end
      label = "f#{copies}"
      stepped = ophis.map do |i|
        to = substitute.call(i.drop(3).find { |x| x[0] == latch }[1], env)
        ["let", fresh.call, i[2], ["select", last, to, i[1]]]
      end
      to_of = ophis.zip(stepped).to_h { |i, to| [i[1], to[3][2]] }
      restarted = iphis.map { |i| ["let", fresh.call, i[2], ["select", last, to_of.fetch(inits[i[1]], inits[i[1]]), nexts[i[1]]]] }
      started = ->(i, p) { constant.call(inits[i[1]]) ? inits[i[1]] : ophis.find { |o| o[1] == inits[i[1]] }.drop(3).find { |x| x[0] == p }[1] }
      blocks[outer] = [
        *ophis.zip(stepped).map { |i, to| [*i.take(3), *i.drop(3).map { |x| x[0] == latch ? [label, to[1]] : x }] },
        *iphis.zip(restarted).map { |i, to| [*i.take(3), *(preds[outer] - [latch]).map { |p| [p, started.call(i, p)] }, [label, to[1]]] },
        *olets, ["condbr", oterm[1], *oterm.drop(2).map { |to| to == (before.first || head) ? label : to }]
      ]
      [*before, head, *chain, *after].each { |l| blocks.delete(l) }
      if counter
        from = (preds[outer] - [latch]).map { |p| [p, ["const", "int", "0"]] }
        blocks[outer].unshift(["phi", counter[0], "int", *from, [label, counter[1]]])
      end
      blocks[label] = [*pre, *ilets, *live_lets, *body, *kept_values.to_a, *again, *post, *stepped, *restarted, ["br", outer]]
      flattened << outer
      true
    end
  end
  nil while step.call
end

registers = [] # [name, width]: phi values and the value each load last read
wires = []     # [name, width]: everything else, so dependent operations chain within a cycle
addresses = {} # "%6" => [pointer register, index operand]
loads = {}     # "%7" => pointer register
defs = {}      # "%3" => the operands its wire reads
lets = {}      # "%3" => what it is computed from
declare = lambda do |reg, type, list|
  w, s = int_type.call(type)
  name = "v_#{reg.delete_prefix('%')}"
  values[reg] = [name, w, s]
  list << [name, w]
end
pointer_of = lambda do |o|
  addresses[o] || (pointers[o] && [o, ["const", "int", "0"]])
end
# Every value is declared before any use is printed: a phi may name a value of a later block.
blocks.each_value do |instrs|
  instrs.each do |i|
    case i[0]
    when "phi" then declare.call(i[1], i[2], registers)
    when "let"
      reg, type, rv = i[1], i[2], i[3]
      next if %w[index bitcast].include?(rv[0]) && strip.call(type).is_a?(Array)
      declare.call(reg, type, wires)
      registers << ["r_#{reg.delete_prefix('%')}", values[reg][1]] if rv[0] == "load"
      lets[reg] = rv
    end
  end
end

literal = ->(w, v) { "#{w}'h#{(v & ((1 << w) - 1)).to_s(16)}" }
stage = {}      # value of a pipelined loop => the stage that has it
reading = [nil] # the stage whose logic is being printed, nil outside a pipeline
widened = {}   # value => the narrower value it extends, delayed in its place
delayed = Hash.new(0) # value => the last stage that reads a delayed copy of it
named = lambda do |o|
  name = values[o][0]
  at = reading[0]
  next name unless at && stage.key?(o) && stage[o] < at
  delayed[o] = [delayed[o], at].max
  "p_#{o.delete_prefix('%')}_#{at}"
end
at_stage = lambda do |n, &block|
  before = reading[0]
  reading[0] = n
  begin
    block.call
  ensure
    reading[0] = before
  end
end

operand = lambda do |o|
  return literal.call(int_type.call(o[1])[0], o[2] == "true" ? 1 : o[2] == "false" ? 0 : Integer(o[2])) if o.is_a?(Array) && o[0] == "const"
  values[o] or refuse("operand #{o.inspect}")
  named.call(o)
end
width_of = ->(o) { o.is_a?(Array) ? int_type.call(o[1])[0] : values.fetch(o)[1] }
# The value of operand o at w bits, extended by its own signedness.
resize = lambda do |o, w|
  return literal.call(w, o[2] == "true" ? 1 : Integer(o[2])) if o.is_a?(Array) && o[0] == "const" && o[2] != "false"
  _, from, signed = values[o] || [nil, width_of.call(o), false]
  if reading[0] && widened.key?(o) && stage.fetch(o, reading[0]) < reading[0] && w <= from
    next resize.call(widened[o], w)
  end
  name = operand.call(o)
  if from == w then name
  elsif from > w then "#{name}[#{w - 1}:0]"
  elsif signed then "{#{name}[#{from - 1}] repeat #{w - from}, #{name}}"
  else "{#{w - from}'h0, #{name}}"
  end
end

BINARY = { "wadd" => "+", "wsub" => "-", "wmul" => "*", "and" => "&", "or" => "|", "xor" => "^",
           "eq" => "==", "ne" => "!=", "lt.s" => "<:", "lt.u" => "<:", "le.s" => "<=", "le.u" => "<=" }.freeze

# A product with a constant, such as a row's address, as at most three shifted copies added or subtracted. As a product Yosys
# gives it a DSP block, whose delay nextpnr 0.11.1 leaves out, on the way to a block RAM's address in the same cycle.
# shifts_of: the constant modulo 2**w as [shift, negative] terms (no two digits next to each other), nil if it takes more.
shifts_of = lambda do |v, w|
  v &= (1 << w) - 1
  terms = []
  (0...w).each do |k|
    next if v[0] == 0 ? (v >>= 1; true) : false
    negative = v & 3 == 3
    terms << [k, negative]
    v = (negative ? v + 1 : v - 1) >> 1
  end
  terms if terms.size.between?(1, 3)
end
by_constant = lambda do |text, v, w|
  first, *rest = shifts_of.call(v, w).sort_by { |k, negative| [negative ? 1 : 0, -k] }
  term = ->(k) { k == 0 ? text : "(#{text} << #{k})" }
  "#{"#{literal.call(w, 0)} - " if first[1]}#{term.call(first[0])}#{rest.map { |k, negative| " #{negative ? '-' : '+'} #{term.call(k)}" }.join}"
end

# The bits of a value that may be 1. An addition whose operands have none in common is an "or": the steps of a binary search,
# u + 64 with u 0 or 128, take no adder then, and an index made of them needs no hardware for its range check.
may_be = {}
bits_of = lambda do |o|
  w = width_of.call(o)
  all = (1 << w) - 1
  next number_of.call(o) & all if constant.call(o)
  next may_be[o] if may_be.key?(o)
  may_be[o] = all # until it is known
  rv = lets[o]
  may_be[o] = if rv.is_a?(String) then width_of.call(rv) == w ? bits_of.call(rv) : all
              elsif rv.nil? || loads.key?(o) then all
              else
                op, _, a, b = rv
                case op
                when "const" then number_of.call(rv) & all
                when "select" then width_of.call(rv[2]) == w && width_of.call(rv[3]) == w ? bits_of.call(rv[2]) | bits_of.call(rv[3]) : all
                when "wadd" then x, y = bits_of.call(a), bits_of.call(b); x & y == 0 ? (x | y) & all : all
                when "and" then bits_of.call(a) & bits_of.call(b) & all
                when "or", "xor" then (bits_of.call(a) | bits_of.call(b)) & all
                else all
                end
              end
end
# The wires: one assign for each operation.
assigns = []
blocks.each_value do |instrs|
  instrs.each do |i|
    next unless i[0] == "let"
    reg, type, rv = i[1], i[2], i[3]
    op = rv[0]
    if op == "index"
      base, idx, size = rv[1], rv[2], rv[3]
      ptr = pointers[base] or refuse("index of something other than a pointer parameter")
      refuse "element size #{size}" unless Integer(size) * 8 == ptr[1][0]
      addresses[reg] = [base, idx]
    end
  end
end
blocks.each_value do |instrs|
  instrs.each do |i|
    next unless i[0] == "let"
    reg, rv = i[1], i[3]
    next if rv[0] == "index"
    if rv[0] == "load" && !rv.is_a?(String)
      base, = pointer_of.call(rv[2])
      refuse "load from something other than a pointer parameter" unless base
      loads[reg] = base
    else
      if rv[0] == "iconv" && rv[2].is_a?(String) && strip.call(i[2]) != "bool" && width_of.call(rv[2]) < values[reg][1]
        widened[reg] = rv[2]
      end
      defs[reg] = if rv.is_a?(String) || rv[0] == "const" then [rv]
                  elsif rv[0] == "select" then rv.drop(1)
                  elsif %w[iconv not wneg cshl cshr].include?(rv[0]) then [rv[2]]
                  else rv.drop(2)
                  end
    end
  end
end

# A pipeline: an innermost loop whose body is one path, with each memory accessed at most once an iteration, so that no
# order between iterations has to be kept. A new iteration starts each cycle. Values live in the stage that has them:
# a load's data one stage after its address, a phi in the stage that computes its next value.
# An index as a sum: its low 32 bits are the sum of value * factor, and of the factor of nil.
linear = lambda do |o|
  next { nil => number_of.call(o) } if constant.call(o)
  rv = lets[o]
  op, _, a, b = rv.is_a?(Array) ? rv : nil
  scaled = ->(x, by) { linear.call(x).transform_values { |v| v * by } }
  wide = ->(x) { constant.call(x) || values[x][1] >= 32 } # narrower ones wrap around earlier
  next linear.call(rv) if rv.is_a?(String)
  next { o => 1 } unless wide.call(o)
  case op
  when "wadd", "wsub" then linear.call(a).merge(scaled.call(b, op == "wadd" ? 1 : -1)) { |_, x, y| x + y }
  when "wmul"
    if constant.call(b) then scaled.call(a, number_of.call(b))
    elsif constant.call(a) then scaled.call(b, number_of.call(a))
    else { o => 1 }
    end
  when "cshl" then constant.call(b) ? scaled.call(a, 1 << number_of.call(b)) : { o => 1 }
  when "iconv" then wide.call(a) ? linear.call(a) : { o => 1 }
  else { o => 1 }
  end
end
# The distance of index b from index a if it is constant.
distance = lambda do |a, b|
  difference = linear.call(b).merge(linear.call(a).transform_values(&:-@)) { |_, x, y| x + y }
  fixed = difference.delete(nil) || 0
  next unless difference.values.all? { |v| v % (1 << 32) == 0 }
  fixed %= 1 << 32
  fixed[31] == 1 ? fixed - (1 << 32) : fixed
end
owner = {}
pipelines = {} # header => {body:, exit:, instrs:, stages:, accesses:, cond:, negate:}
pred_count = count_preds.call
column = {} # load of a memory with lanes => its element of the row, if that is always the same one
blocks.each do |head, instrs|
  break if opts["no-pipeline"]
  term = instrs.last
  chain, exit_to, negate = loop_at.call(head, pred_count)
  next unless chain
  header = instrs[0...-1]
  body = chain.flat_map { |l| blocks[l][0...-1] }
  next if header.any? { |i| i[0] == "store" || (i[0] == "let" && loads.key?(i[1])) }
  all = (header + body).reject { |i| %w[loc likely unlikely].include?(i[0]) }
  accesses = all.filter_map do |i|
    addr = i[0] == "store" ? i[2] : (loads.key?(i[1]) && i[0] == "let" ? i[3][2] : nil)
    next unless addr
    base, idx = pointer_of.call(addr)
    { instr: i, base: base, idx: idx, data: (i[3] if i[0] == "store"), guard: i[0] == "store" ? i[4] : guard_of[i[1]] }
  end
  next if accesses.any? { |x| x[:base].nil? }
  # Several accesses to one memory are one access if they can only be in the same row: `group` has all of them with their
  # distance from the lowest one, which stands for them.
  columns = {}
  accesses = accesses.group_by { |x| x[:base] }.flat_map do |base, group|
    next [group[0]] if group.size == 1
    # one after another, in the one iteration of several that has them
    next group.each { |x| x[:serial] = period[x[:guard]] } if group.all? { |x| x[:guard] && x[:guard] == group[0][:guard] } && period[group[0][:guard]]
    n = lanes[pointers[base][0]]
    from_first = group.map { |x| distance.call(group[0][:idx], x[:idx]) }
    break unless from_first.all?
    from_lowest = from_first.map { |d| d - from_first.min }
    span = from_lowest.max
    break if span >= n
    if group[0][:data] # a whole row, each element once
      break unless group.all? { |x| x[:data] } && from_lowest.sort == [*0...n] && group.map { |x| x[:guard] }.uniq.size == 1
    else
      break if group.any? { |x| x[:data] }
      group.zip(from_lowest) { |x, d| columns[x[:instr][1]] = d } if span == n - 1
    end
    [group[from_lowest.index(0)].merge(group: group.zip(from_lowest), span: span)]
  end
  next unless accesses
  # `local` is the first stage that can use a value. A product is computed in the stage before that, from operands that
  # were there one stage earlier still (with 2 registers); where that does not work out, without registers.
  products = all.select { |i| i[0] == "let" && i[3][0] == "wmul" && i[3].drop(2).all?(String) }.map { |i| i[1] }
  local = nil
  registered = [mult_registers, 0].uniq.find do |count|
    local = {}
    all.each { |i| local[i[1]] = 0 if i[0] == "phi" || (i[0] == "let" && !addresses.key?(i[1])) }
    extra = products.to_h { |o| [o, count] }
    sums.each { |o| extra[o] = 1 if local.key?(o) && count > 0 }
    settled = (0..64).any? do
      before = local.dup
      all.each do |i|
        case i[0]
        when "phi" then local[i[1]] = local.fetch(i.drop(3).find { |x| x[0] == chain.last }[1], 0)
        when "let"
          next if addresses.key?(i[1])
          local[i[1]] = if loads.key?(i[1]) then local.fetch(pointer_of.call(i[3][2])[1], 0) + 1
                        else (defs[i[1]].map { |o| local.fetch(o, 0) }.max || 0) + extra.fetch(i[1], 0)
                        end
        end
      end
      before == local
    end
    same = accesses.all? { |x| x[:group].nil? || x[:group].map { |y, _| local.fetch(y[:idx], 0) }.uniq.size == 1 }
    settled && same && local.fetch(term[1], 0) == 0 # else a recurrence through memory, or a condition that waits for data
  end
  next unless registered
  of = ->(o) { local.fetch(o, 0) }
  # Only the header's phis hold their last value once the pipeline has drained.
  inside = local.keys - header.filter_map { |i| i[1] if i[0] == "phi" }
  outside = blocks.reject { |l, _| l == head || chain.include?(l) }.values.flatten
  next unless (inside & outside).empty?
  # A load that shares its port is asked for as late as what reads it allows, so that the ones of an iteration are close.
  accesses.each do |x|
    reg = x[:instr][1]
    next unless x[:serial] && !x[:data]
    readers = all.select { |i| i[0] != "loc" && i.flatten.drop(2).include?(reg) }
    next unless readers.all? { |i| i[0] == "let" && defs.key?(i[1]) }
    local[reg] = [local[reg], readers.map { |i| local.fetch(i[1], 0) }.min.to_i].max
  end
  accesses.each do |x|
    x[:stage] = [x, *x[:group]&.map(&:first)].map { |y| [of.call(y[:idx]), y[:data] ? of.call(y[:data]) : 0, of.call(y[:guard])].max }.max
    x[:stage] = [x[:stage], local[x[:instr][1]] - 1].max if x[:serial] && !x[:data]
  end
  # A guarded load's data is one stage after it is asked for, so the guard may not be later than that; accesses that share
  # a port may not meet there, in this iteration or with the next that has them.
  next if accesses.any? { |x| x[:guard] && !x[:data] && !x[:group] && x[:stage] != local[x[:instr][1]] - 1 }
  next unless accesses.select { |x| x[:serial] }.group_by { |x| x[:base] }.all? do |_, group|
    at = group.map { |x| x[:stage] }
    at.uniq.size == at.size && at.max - at.min < group[0][:serial]
  end
  stages = (local.values + accesses.map { |x| x[:stage] }).max.to_i + 1
  stage.merge!(local)
  [*products, *sums.select { |o| local.key?(o) }].each { |o| stage[o] -= 1 } if registered > 0
  column.merge!(columns)
  local.each_key { |o| owner[o] = head }
  pipelines[head] = { last: chain.last, exit: exit_to, phis: header.select { |i| i[0] == "phi" }, stages: stages,
                      accesses: accesses, cond: term[1], negate: negate, id: pipelines.size }
end

# A flattened loop that is no pipeline would be slower than the loops it was made of: again, without that one.
failed = flattened.select { |head| blocks.key?(head) && !pipelines.key?(head) }
unless failed.empty?
  exec(RbConfig.ruby, __FILE__, *ARGV.reject { |arg| arg.start_with?("--keep=") }, "--keep=#{(kept + failed).join(',')}")
end

blocks.each_value do |instrs|
  instrs.each do |i|
    next unless i[0] == "let"
    reg, type, rv = i[1], i[2], i[3]
    op = rv[0]
    next if op == "index" || loads.key?(reg)
    reading[0] = stage[reg]
    if rv.is_a?(String) || op == "const" # a copy: what `&&` and `?:` leave behind
      expr = resize.call(rv, values[reg][1])
    elsif op == "iconv"
      src_op = rv[2]
      expr = if strip.call(type) == "bool" then "#{operand.call(src_op)} != #{literal.call(width_of.call(src_op), 0)}"
             else resize.call(src_op, int_type.call(type)[0])
             end
    elsif BINARY[op]
      a, b = rv[2], rv[3]
      w = width_of.call(a)
      a_text, b_text = resize.call(a, w), resize.call(b, w)
      a_text, b_text = "$signed(#{a_text})", "$signed(#{b_text})" if op.end_with?(".s")
      expr = if op == "wmul" && constant.call(b) && shifts_of.call(number_of.call(b), w) then by_constant.call(a_text, number_of.call(b), w)
             elsif op == "wmul" && constant.call(a) && shifts_of.call(number_of.call(a), w) then by_constant.call(b_text, number_of.call(a), w)
             elsif op.start_with?("le.") then "!(#{b_text} <: #{a_text})" # one carry chain; Yosys makes `<=` of "less" and "equal"
             elsif op == "wadd" && bits_of.call(a) & bits_of.call(b) == 0 then "#{a_text} | #{b_text}"
             else "#{a_text} #{BINARY[op]} #{b_text}"
             end
    elsif op == "cshl" || op == "cshr" # only by a constant in range, where the C check cannot fail
      by = rv[3]
      w = values[reg][1]
      refuse "shift by a value that is not a constant" unless by.is_a?(Array) && by[0] == "const" && !rv[2].is_a?(Array)
      k = Integer(by[2])
      refuse "shift by #{k} of #{w} bits" unless k >= 0 && k < w
      value = resize.call(rv[2], w)
      expr = if k == 0 then value
             elsif op == "cshl" then "{#{value}[#{w - 1 - k}:0], #{k}'h0}"
             elsif values[reg][2] then "{#{value}[#{w - 1}] repeat #{k}, #{value}[#{w - 1}:#{k}]}"
             else "{#{k}'h0, #{value}[#{w - 1}:#{k}]}"
             end
    elsif op == "select"
      w = values[reg][1]
      expr = "if #{operand.call(rv[1])} ? #{resize.call(rv[2], w)} : #{resize.call(rv[3], w)}"
    elsif op == "not" || op == "wneg"
      value = resize.call(rv[2], values[reg][1])
      expr = op == "not" ? "~#{value}" : "#{literal.call(values[reg][1], 0)} - #{value}"
    else
      refuse "operation #{op}"
    end
    assigns << "assign #{values[reg][0]} = #{expr};"
    reading[0] = nil
  end
end

# The loads whose data an operand reads, through any chain of wires.
loads_of = {}
needs = lambda do |o|
  next [] unless o.is_a?(String)
  loads_of[o] ||= loads.key?(o) ? [o] : defs.fetch(o, []).flat_map { |x| needs.call(x) }.uniq
end

# The port of a memory with lanes. `outside` is the condition that raises o_error, `row` the address and `columns` the
# assignments that remember which element of the row each load wants.
at_row = lambda do |name, idx, span = 0|
  bits = column_bits[name]
  index = resize.call(idx, 32)
  low = resize.call(idx, bits) if bits > 0
  outside = "#{index} >= 32'd#{depths[name]}"
  outside = "(#{outside} || #{low} >: #{bits}'d#{lanes[name] - 1 - span})" if span > 0
  row = if bits == 0 then resize.call(idx, abits[name])
        elsif constant.call(idx) then literal.call(abits[name], number_of.call(idx) >> bits)
        else "((#{index}) >> #{bits}) as #{abits[name]}"
        end
  [row, outside]
end
columns_of = lambda do |name, loaded| # [load, index]...
  next [] if lanes[name] == 1
  loaded.reject { |reg, _| column.key?(reg) }.map { |reg, idx| "c_#{reg.delete_prefix('%')} = #{resize.call(idx, column_bits[name])};" }
end
write = lambda do |name, width, idx, data, enable|
  value = resize.call(data, width)
  next ["o_#{name}_wdata = #{value};", "o_#{name}_we = #{enable};"] if lanes[name] == 1
  ["o_#{name}_wdata = {#{value} repeat #{lanes[name]}};",
   "o_#{name}_we = if #{enable} ? #{lanes[name]}'d1 << #{resize.call(idx, column_bits[name])} : 0;"]
end

# A state is a point of the program, [block, instruction, loads issued the cycle before whose data arrives now].
numbers = {}
queue = []
state_of = lambda do |point|
  numbers[point] ||= begin
    queue << point
    numbers.size + 1
  end
end

# The phi assignments of the edge from `from` to `to` (non-blocking, so parallel), without the ones that change nothing.
phi_copies = lambda do |from, to|
  blocks.fetch(to).select { |i| i[0] == "phi" }.filter_map do |phi|
    arm = phi.drop(3).find { |a| a[0] == from } or refuse("phi without an arm for block #{from}")
    [phi[1], arm[1]] unless arm[1] == phi[1]
  end
end

MAX_BRANCHES = 4 # per state: a chain of diamonds would otherwise double the text at each one

# The logic of one cycle from (block, k). `busy` are the ports used, `fresh` the loads issued, both in this cycle. Returns
# [combinational lines, clocked lines]. The cycle ends where it needs a busy port, the data of a fresh load or a
# register that an edge is about to change; `seen` stops a loop with none of these.
walk = lambda do |block, k, busy, fresh, seen, branches|
  instrs = blocks.fetch(block)
  stop = ->(at) { [[], ["st = @#{state_of.call([block, at, fresh])};"]] }
  waits = ->(*ops) { ops.any? { |o| !(needs.call(o) & fresh).empty? } }
  # An access to port `base` at `idx`, with what follows it nested under the range check.
  access = lambda do |base, idx, comb, columns, rest|
    name = pointers[base][0]
    depth = depths[name]
    index = resize.call(idx, 32)
    rest_comb, rest_ff = rest.call(name)
    rest_ff = columns + rest_ff
    [["o_#{name}_addr = #{at_row.call(name, idx)[0]};", *comb,
      *(rest_comb.empty? ? [] : ["if #{index} <: 32'd#{depth} {", *rest_comb, "}"])],
     ["if #{index} >= 32'd#{depth} {", "o_error = 1;", "st = 0;", "} else {", *rest_ff, "}"]]
  end
  # The edge to `to`: phi assignments end the cycle, otherwise it goes on into `to`.
  edge = lambda do |to, at, depth_now|
    copies = phi_copies.call(block, to)
    if copies.empty? && !seen.include?(to) && !pipelines.key?(to)
      next walk.call(to, 0, busy, fresh, seen + [to], depth_now)
    end
    return_to = "st = @#{state_of.call([to, 0, fresh])};"
    [[], copies.map { |dst, v| "#{values[dst][0]} = #{resize.call(v, values[dst][1])};" } + [return_to]]
  end

  i = instrs[k]
  case i[0]
  when "phi", "loc", "likely", "unlikely" then walk.call(block, k + 1, busy, fresh, seen, branches)
  when "let"
    next walk.call(block, k + 1, busy, fresh, seen, branches) unless i[3][0] == "load"
    refuse "a load of some iterations outside a pipeline" if guard_of[i[1]]
    base, idx = pointer_of.call(i[3][2])
    next stop.call(k) if busy.include?(base) || waits.call(idx)
    access.call(base, idx, [], columns_of.call(pointers[base][0], [[i[1], idx]]), ->(_) { walk.call(block, k + 1, busy + [base], fresh + [i[1]], seen, branches) })
  when "store"
    base, idx = pointer_of.call(i[2])
    refuse "store to something other than a pointer parameter" unless base
    refuse "a store of some iterations outside a pipeline" if i[4]
    next stop.call(k) if busy.include?(base) || waits.call(idx, i[3])
    index = resize.call(idx, 32)
    name = pointers[base][0]
    data = write.call(name, pointers[base][1][0], idx, i[3], "#{index} <: 32'd#{depths[name]}")
    access.call(base, idx, data, [], ->(_) { walk.call(block, k + 1, busy + [base], fresh, seen, branches) })
  when "br"
    # A phi source that is still in flight cannot be copied yet.
    next stop.call(k) if phi_copies.call(block, i[1]).any? { |_, v| waits.call(v) }
    edge.call(i[1], k, branches)
  when "condbr"
    arms = [i[2], i[3]]
    next stop.call(k) if branches >= MAX_BRANCHES || waits.call(i[1]) ||
                         arms.any? { |to| phi_copies.call(block, to).any? { |_, v| waits.call(v) } }
    yes = edge.call(i[2], k, branches + 1)
    no = edge.call(i[3], k, branches + 1)
    cond = operand.call(i[1])
    comb = yes[0].empty? && no[0].empty? ? [] : ["if #{cond} {", *yes[0], "} else {", *no[0], "}"]
    [comb, ["if #{cond} {", *yes[1], "} else {", *no[1], "}"]]
  when "ret"
    next stop.call(k) if ret_width > 0 && waits.call(i[1])
    [[], [("o_result = #{resize.call(i[1], ret_width)};" if ret_width > 0), "o_done = 1;", "st = 0;"].compact]
  else
    refuse "instruction #{i[0]}"
  end
end

# The one state of a pipelined loop. Stage 0 issues while the loop condition holds, stage s while vld_s; the loop is left
# once the condition has failed and the last iteration is through.
pipeline_state = lambda do |head|
  pl = pipelines[head]
  vld = ->(s) { "vld_#{pl[:id]}_#{s}" }
  cond = at_stage.call(0) { operand.call(pl[:cond]) }
  cond = "!#{cond}" if pl[:negate]
  active = ->(s) { s == 0 ? cond : vld.call(s) }
  comb = []
  ff = []
  errors = []
  (1...pl[:stages]).each { |s| ff << "#{vld.call(s)} = #{active.call(s - 1)};" }
  pl[:accesses].each do |x|
    at_stage.call(x[:stage]) do
      port, (ew, _) = pointers[x[:base]]
      row, outside = at_row.call(port, x[:idx], x.fetch(:span, 0))
      lines = ["o_#{port}_addr = #{row};"]
      wanted = x[:guard] ? " && #{operand.call(x[:guard])}" : "" # a store that only some iterations do
      if x[:data] && x[:group]
        elements = x[:group].sort_by { |_, d| -d }.map { |y, _| resize.call(y[:data], ew) }
        lines += ["o_#{port}_wdata = {#{elements.join(', ')}};", "o_#{port}_we = if !(#{outside})#{wanted} ? #{literal.call(lanes[port], -1)} : 0;"]
      elsif x[:data]
        lines += write.call(port, ew, x[:idx], x[:data], "#{resize.call(x[:idx], 32)} <: 32'd#{depths[port]}#{wanted}")
      else
        ff.concat(columns_of.call(port, (x[:group] || [[x]]).map { |y, _| [y[:instr][1], y[:idx]] }))
      end
      comb.push("if #{active.call(x[:stage])}#{wanted if x[:serial]} {", *lines, "}")
      errors.push("if #{active.call(x[:stage])} && #{outside}#{wanted} {", "o_error = 1;", "st = 0;", "}")
    end
  end
  pl[:phis].each do |phi|
    s = stage[phi[1]]
    next_value = phi.drop(3).find { |x| x[0] == pl[:last] }[1]
    next if next_value == phi[1]
    at_stage.call(s) do
      ff.push("if #{active.call(s)} {", "#{values[phi[1]][0]} = #{resize.call(next_value, values[phi[1]][1])};", "}")
    end
  end
  drained = ["!(#{cond})", *(1...pl[:stages]).map { |s| "!#{vld.call(s)}" }].join(" && ")
  out = phi_copies.call(head, pl[:exit]).map { |dst, v| "#{values[dst][0]} = #{resize.call(v, values[dst][1])};" }
  ff.push("if #{drained} {", *out, "st = @#{state_of.call([pl[:exit], 0, []])};", "}")
  [comb, ff + errors]
end

first = blocks.keys.first
state_of.call([first, 0, []])
states = [] # state n + 1 is states[n]: {ff:, comb:}; state 0 is idle
data_of = lambda do |reg|
  name, (w, _) = pointers[loads[reg]]
  next "i_#{name}_rdata" if lanes[name] == 1
  next "i_#{name}_rdata[#{(column[reg] + 1) * w - 1}:#{column[reg] * w}]" if column.key?(reg)
  "i_#{name}_rdata[{c_#{reg.delete_prefix('%')}, #{(w - 1).bit_length}'h0}+:#{w}]"
end
loads.each do |reg, base|
  bits = column_bits[pointers[base][0]]
  registers << ["c_#{reg.delete_prefix('%')}", bits] if bits > 0 && !column.key?(reg)
end
arriving = Hash.new { |h, reg| h[reg] = [] } # load => the states in which its data arrives
until queue.empty?
  block, k, pending = queue.shift
  number = numbers.fetch([block, k, pending])
  pending.each { |reg| arriving[reg] << number }
  comb, ff =
    if !pipelines.key?(block) then walk.call(block, k, [], [], [block], 0)
    elsif !pending.empty? then [[], ["st = @#{state_of.call([block, 0, []])};"]]
    else
      pipelines[block][:accesses].each do |x|
        (x[:group] || [[x]]).each { |y, _| arriving[y[:instr][1]] << number unless y[:data] }
      end
      pipeline_state.call(block)
    end
  captures = pending.map { |reg| "r_#{reg.delete_prefix('%')} = #{data_of.call(reg)};" }
  states << { comb: comb, ff: captures + ff }
  refuse "more than 1000 states" if states.size > 1000
end
sbits = states.size.bit_length
states.each { |s| s[:ff].map! { |l| l.sub(/st = @(\d+);/) { "st = #{sbits}'d#{$1};" } } }
# A load's value: the RAM's output in the cycle it arrives, the captured copy afterwards.
loads.each_key do |reg|
  name, register = values[reg][0], "r_#{reg.delete_prefix('%')}"
  here = arriving.fetch(reg, []).map { |n| "st == #{sbits}'d#{n}" }.join(" || ")
  assigns << "assign #{name} = if #{here.empty? ? '1\'b0' : here} ? #{data_of.call(reg)} : #{register};"
end

shifts = Hash.new { |h, k| h[k] = [] } # pipeline header => the assignments of its delayed copies
delayed.each do |o, last|
  head = owner.fetch(o)
  from = values[o][0]
  ((stage[o] + 1)..last).each do |s|
    to = "p_#{o.delete_prefix('%')}_#{s}"
    registers << [to, values[o][1]]
    shifts[head] << "#{to} = #{from};"
    from = to
  end
end
valids = pipelines.values.flat_map { |pl| (1...pl[:stages]).map { |s| "vld_#{pl[:id]}_#{s}" } }
valids.each { |v| registers << [v, 1] }
shifts.each do |head, lines|
  n = numbers.fetch([head, 0, []])
  states[n - 1][:ff] = lines + states[n - 1][:ff]
end

name = opts["module"] || opts["top"]
ports = ["i_clk: input clock", "i_rst: input reset", "i_start: input logic", "o_done: output logic", "o_error: output logic"]
ports << "o_result: output logic<#{ret_width}>" if ret_width > 0
scalars.each { |n, w| ports << "i_#{n}: input logic<#{w}>" }
pointers.each_value do |n, (w, _)|
  ports += ["o_#{n}_addr: output logic<#{abits[n]}>", "i_#{n}_rdata: input logic<#{w * lanes[n]}>",
            "o_#{n}_we: output logic#{"<#{lanes[n]}>" if lanes[n] > 1}", "o_#{n}_wdata: output logic<#{w * lanes[n]}>"]
end
bound = if floor.nil? then "no floor for its cycles, a branch depends on data"
        else "at least #{floor[2]} cycles#{", #{floor[1]} accesses to #{floor[0]}" if floor[1] > 0}"
        end
out = +"// Generated by scripts/pathb-veryl-emit.rb from #{opts['top']}: #{states.size} states, #{bound}.\n" \
      "// Elements: #{depths.map { |port, n| "#{port} #{n}" }.join(', ')}.\nmodule #{name} (\n"
ports.each { |p| out << "    #{p},\n" }
out << ") {\n    var st: logic<#{sbits}>;\n"
(registers + wires).each { |n, w| out << "    var #{n}: logic<#{w}>;\n" }
assigns.each { |a| out << "    #{a}\n" }
out << "\n    always_comb {\n"
pointers.each_value do |n, (w, _)|
  out << "        o_#{n}_addr = 0;\n        o_#{n}_we = 0;\n        o_#{n}_wdata = 0;\n"
end
out << "        case st {\n"
states.each_with_index do |s, n|
  out << "            #{sbits}'d#{n + 1}: {\n #{s[:comb].join("\n ")}\n }\n" unless s[:comb].empty?
end
out << "            default: {}\n        }\n    }\n\n    always_ff (i_clk, i_rst) {\n        if_reset {\n"
out << "            st = 0;\n            o_done = 0;\n            o_error = 0;\n"
out << "            o_result = 0;\n" if ret_width > 0
registers.each { |n, _| out << "            #{n} = 0;\n" }
out << "        } else {\n            case st {\n"
out << "            #{sbits}'d0: {\n if i_start {\n o_done = 0;\n o_error = 0;\n #{valids.map { |v| "#{v} = 0;" }.join("\n ")}\n st = #{sbits}'d1;\n }\n }\n"
states.each_with_index { |s, n| out << "            #{sbits}'d#{n + 1}: {\n #{s[:ff].join("\n ")}\n }\n" }
out << "            default: {\n st = 0;\n }\n            }\n        }\n    }\n}\n"
puts out
