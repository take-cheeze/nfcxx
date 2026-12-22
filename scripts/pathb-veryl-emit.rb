#!/usr/bin/env ruby
# Path B to Veryl (prototype, docs/notes/veryl-hls.md): one function of a stage 2 IR module becomes a state machine.
# The IR is first put in SSA form (scripts/pathb-ssa.rb). Operations are wires, so dependent ones chain within a cycle;
# phi values and loaded data are registers. A state lasts until it needs a RAM port a second time, data it has only just
# asked for, or a register that changes at the clock edge. No pipelining. A pointer parameter is a memory port:
# synchronous RAM of --depth elements outside the module, read data one cycle after the address. An index outside it
# raises o_error.
# Anything not handled is refused (exit 3), never dropped.
#   scripts/pathb-veryl-emit.rb --top=NAME --depth=N [--module=NAME] FILE.ir > kernel.veryl
require "rbconfig"

def refuse(why)
  warn "refused: #{why}"
  exit 3
end

opts = {}
file = nil
ARGV.each do |arg|
  if arg =~ /\A--(top|depth|module)=(.+)\z/ then opts[$1] = $2
  else file = arg
  end
end
abort "usage: pathb-veryl-emit.rb --top=NAME --depth=N [--module=NAME] FILE.ir" unless file && opts["top"] && opts["depth"]
depth = Integer(opts["depth"])
abort "--depth must be at least 2" if depth < 2
abits = (depth - 1).bit_length

text = IO.popen([RbConfig.ruby, "#{__dir__}/pathb-ssa.rb", file], &:read)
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
params = fn.find { |x| x.is_a?(Array) && x[0] == "params" }.drop(1)
params.each do |p|
  refuse "parameter #{p.inspect}" unless p[0] == "param"
  reg, name, type = p[1], p[2][1..-2], strip.call(p[3])
  if type.is_a?(Array) && type[0] == "ptr"
    pointers[reg] = [name, int_type.call(type[1])]
  else
    w, s = int_type.call(type)
    values[reg] = ["i_#{name}", w, s]
    scalars << [name, w]
  end
end
ret = fn.find { |x| x.is_a?(Array) && x[0] == "ret" && x.size == 2 }[1]
ret_width = ret == "void" ? 0 : int_type.call(ret)[0]
refuse "a local that stays in memory" if fn.any? { |x| x.is_a?(Array) && x[0] == "slot" }
blocks = fn.select { |x| x.is_a?(Array) && x[0] == "bb" }.to_h { |x| [x[1], x.drop(2)] }

registers = [] # [name, width]: phi values and the value each load last read
wires = []     # [name, width]: everything else, so dependent operations chain within a cycle
addresses = {} # "%6" => [pointer register, index operand]
loads = {}     # "%7" => pointer register
defs = {}      # "%3" => the operands its wire reads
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
    end
  end
end

literal = ->(w, v) { "#{w}'h#{(v & ((1 << w) - 1)).to_s(16)}" }
operand = lambda do |o|
  return literal.call(int_type.call(o[1])[0], o[2] == "true" ? 1 : o[2] == "false" ? 0 : Integer(o[2])) if o.is_a?(Array) && o[0] == "const"
  (values[o] or refuse("operand #{o.inspect}"))[0]
end
width_of = ->(o) { o.is_a?(Array) ? int_type.call(o[1])[0] : values.fetch(o)[1] }
# The value of operand o at w bits, extended by its own signedness.
resize = lambda do |o, w|
  return literal.call(w, o[2] == "true" ? 1 : Integer(o[2])) if o.is_a?(Array) && o[0] == "const" && o[2] != "false"
  name, from, signed = values[o] || [operand.call(o), width_of.call(o), false]
  if from == w then name
  elsif from > w then "#{name}[#{w - 1}:0]"
  elsif signed then "{#{name}[#{from - 1}] repeat #{w - from}, #{name}}"
  else "{#{w - from}'h0, #{name}}"
  end
end

BINARY = { "wadd" => "+", "wsub" => "-", "wmul" => "*", "and" => "&", "or" => "|", "xor" => "^",
           "eq" => "==", "ne" => "!=", "lt.s" => "<:", "lt.u" => "<:", "le.s" => "<=", "le.u" => "<=" }.freeze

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
    reg, type, rv = i[1], i[2], i[3]
    op = rv[0]
    next if op == "index"
    if op == "load"
      base, = pointer_of.call(rv[2])
      refuse "load from something other than a pointer parameter" unless base
      loads[reg] = base
      next
    end
    if rv.is_a?(String) || op == "const" # a copy: what `&&` and `?:` leave behind
      defs[reg] = [rv]
      expr = resize.call(rv, values[reg][1])
    elsif op == "iconv"
      src_op = rv[2]
      defs[reg] = [src_op]
      expr = if strip.call(type) == "bool" then "#{operand.call(src_op)} != #{literal.call(width_of.call(src_op), 0)}"
             else resize.call(src_op, int_type.call(type)[0])
             end
    elsif BINARY[op]
      a, b = rv[2], rv[3]
      defs[reg] = [a, b]
      w = width_of.call(a)
      a_text, b_text = resize.call(a, w), resize.call(b, w)
      a_text, b_text = "$signed(#{a_text})", "$signed(#{b_text})" if op.end_with?(".s")
      expr = "#{a_text} #{BINARY[op]} #{b_text}"
    elsif op == "not" || op == "wneg"
      defs[reg] = [rv[2]]
      value = resize.call(rv[2], values[reg][1])
      expr = op == "not" ? "~#{value}" : "#{literal.call(values[reg][1], 0)} - #{value}"
    else
      refuse "operation #{op}"
    end
    assigns << "assign #{values[reg][0]} = #{expr};"
  end
end

# The loads whose data an operand reads, through any chain of wires.
loads_of = {}
needs = lambda do |o|
  next [] unless o.is_a?(String)
  loads_of[o] ||= loads.key?(o) ? [o] : defs.fetch(o, []).flat_map { |x| needs.call(x) }.uniq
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
  access = lambda do |base, idx, comb, rest|
    name = pointers[base][0]
    index = resize.call(idx, 32)
    rest_comb, rest_ff = rest.call(name)
    [["o_#{name}_addr = #{resize.call(idx, abits)};", *comb,
      *(rest_comb.empty? ? [] : ["if #{index} <: 32'd#{depth} {", *rest_comb, "}"])],
     ["if #{index} >= 32'd#{depth} {", "o_error = 1;", "st = 0;", "} else {", *rest_ff, "}"]]
  end
  # The edge to `to`: phi assignments end the cycle, otherwise it goes on into `to`.
  edge = lambda do |to, at, depth_now|
    copies = phi_copies.call(block, to)
    if copies.empty? && !seen.include?(to)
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
    base, idx = pointer_of.call(i[3][2])
    next stop.call(k) if busy.include?(base) || waits.call(idx)
    access.call(base, idx, [], ->(_) { walk.call(block, k + 1, busy + [base], fresh + [i[1]], seen, branches) })
  when "store"
    base, idx = pointer_of.call(i[2])
    refuse "store to something other than a pointer parameter" unless base
    next stop.call(k) if busy.include?(base) || waits.call(idx, i[3])
    index = resize.call(idx, 32)
    data = ["o_#{pointers[base][0]}_wdata = #{resize.call(i[3], pointers[base][1][0])};",
            "o_#{pointers[base][0]}_we = #{index} <: 32'd#{depth};"]
    access.call(base, idx, data, ->(_) { walk.call(block, k + 1, busy + [base], fresh, seen, branches) })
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

first = blocks.keys.first
state_of.call([first, 0, []])
states = [] # state n + 1 is states[n]: {ff:, comb:}; state 0 is idle
arriving = Hash.new { |h, reg| h[reg] = [] } # load => the states in which its data arrives
until queue.empty?
  block, k, pending = queue.shift
  number = numbers.fetch([block, k, pending])
  pending.each { |reg| arriving[reg] << number }
  comb, ff = walk.call(block, k, [], [], [block], 0)
  captures = pending.map { |reg| "r_#{reg.delete_prefix('%')} = i_#{pointers[loads[reg]][0]}_rdata;" }
  states << { comb: comb, ff: captures + ff }
  refuse "more than 1000 states" if states.size > 1000
end
sbits = states.size.bit_length
states.each { |s| s[:ff].map! { |l| l.sub(/st = @(\d+);/) { "st = #{sbits}'d#{$1};" } } }
# A load's value: the RAM's output in the cycle it arrives, the captured copy afterwards.
loads.each do |reg, base|
  name, register = values[reg][0], "r_#{reg.delete_prefix('%')}"
  here = arriving.fetch(reg, []).map { |n| "st == #{sbits}'d#{n}" }.join(" || ")
  assigns << "assign #{name} = if #{here.empty? ? '1\'b0' : here} ? i_#{pointers[base][0]}_rdata : #{register};"
end

name = opts["module"] || opts["top"]
ports = ["i_clk: input clock", "i_rst: input reset", "i_start: input logic", "o_done: output logic", "o_error: output logic"]
ports << "o_result: output logic<#{ret_width}>" if ret_width > 0
scalars.each { |n, w| ports << "i_#{n}: input logic<#{w}>" }
pointers.each_value do |n, (w, _)|
  ports += ["o_#{n}_addr: output logic<#{abits}>", "i_#{n}_rdata: input logic<#{w}>",
            "o_#{n}_we: output logic", "o_#{n}_wdata: output logic<#{w}>"]
end
out = +"// Generated by scripts/pathb-veryl-emit.rb from #{opts['top']}: #{states.size} states.\nmodule #{name} (\n"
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
out << "            #{sbits}'d0: {\n if i_start {\n o_done = 0;\n o_error = 0;\n st = #{sbits}'d1;\n }\n }\n"
states.each_with_index { |s, n| out << "            #{sbits}'d#{n + 1}: {\n #{s[:ff].join("\n ")}\n }\n" }
out << "            default: {\n st = 0;\n }\n            }\n        }\n    }\n}\n"
puts out
