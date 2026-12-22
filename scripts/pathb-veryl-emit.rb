#!/usr/bin/env ruby
# Path B to Veryl (prototype, docs/notes/veryl-hls.md): one function of a stage 2 IR module becomes a state machine.
# The IR is first put in SSA form (scripts/pathb-ssa.rb). One register per SSA value, one arithmetic operation, memory
# access or jump per state, no chaining and no pipelining. A pointer parameter is a memory port: synchronous RAM of
# --depth elements outside the module, read data one cycle after the address. An index outside it raises o_error.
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

registers = []
wires = []
addresses = {} # "%6" => [pointer register, index operand]
declare = lambda do |reg, type, kind|
  w, s = int_type.call(type)
  name = "v_#{reg.delete_prefix('%')}"
  values[reg] = [name, w, s]
  (kind == :wire ? wires : registers) << [name, w]
  name
end
# Every value is declared before any use is printed: a phi may name a value of a later block.
blocks.each_value do |instrs|
  instrs.each do |i|
    case i[0]
    when "phi" then declare.call(i[1], i[2], :reg)
    when "let"
      next if %w[index bitcast].include?(i[3][0]) && strip.call(i[2]).is_a?(Array)
      declare.call(i[1], i[2], %w[iconv].include?(i[3][0]) ? :wire : :reg)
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

assigns = []
states = []                                 # state n + 1 is states[n]: {ff:, comb:}; state 0 is idle
entry = {}
jumps = []
blocks.each do |label, instrs|
  entry[label] = states.size + 1
  instrs.each do |i|
    step = { ff: [], comb: [] }
    nxt = states.size + 2
    case i[0]
    when "phi", "loc", "likely", "unlikely" then next
    when "let"
      reg, type, rv = i[1], i[2], i[3]
      op = rv[0]
      if op == "index"
        base, idx, size = rv[1], rv[2], rv[3]
        ptr = pointers[base] or refuse("index of something other than a pointer parameter")
        refuse "element size #{size}" unless Integer(size) * 8 == ptr[1][0]
        addresses[reg] = [base, idx]
        next
      elsif op == "iconv"
        w, = int_type.call(type)
        src = rv[2]
        expr = strip.call(type) == "bool" ? "#{operand.call(src)} != #{literal.call(width_of.call(src), 0)}" : resize.call(src, w)
        assigns << "assign #{values[reg][0]} = #{expr};"
        next
      elsif op == "load"
        base, idx = addresses[rv[2]] || (pointers[rv[2]] && [rv[2], ["const", "int", "0"]])
        refuse "load from something other than a pointer parameter" unless base
        name = pointers[base][0]
        index = resize.call(idx, 32)
        step[:comb] << "o_#{name}_addr = #{resize.call(idx, abits)};"
        step[:ff] << "if #{index} >= 32'd#{depth} {\n o_error = 1;\n st = 0;\n } else {\n st = #{nxt};\n }"
        states << step
        states << { ff: ["#{values[reg][0]} = i_#{name}_rdata;", "st = #{nxt + 1};"], comb: [] }
        next
      elsif BINARY[op]
        a, b = rv[2], rv[3]
        w = width_of.call(a)
        a_text, b_text = resize.call(a, w), resize.call(b, w)
        a_text, b_text = "$signed(#{a_text})", "$signed(#{b_text})" if op.end_with?(".s")
        step[:ff] << "#{values[reg][0]} = #{a_text} #{BINARY[op]} #{b_text};"
      elsif op == "not" || op == "wneg"
        src = resize.call(rv[2], values[reg][1])
        step[:ff] << "#{values[reg][0]} = #{op == 'not' ? "~#{src}" : "#{literal.call(values[reg][1], 0)} - #{src}"};"
      else
        refuse "operation #{op}"
      end
      step[:ff] << "st = #{nxt};"
    when "store"
      base, idx = addresses[i[2]] || (pointers[i[2]] && [i[2], ["const", "int", "0"]])
      refuse "store to something other than a pointer parameter" unless base
      name, (ew, _) = pointers[base]
      index = resize.call(idx, 32)
      step[:comb] << "o_#{name}_addr = #{resize.call(idx, abits)};"
      step[:comb] << "o_#{name}_wdata = #{resize.call(i[3], ew)};"
      step[:comb] << "o_#{name}_we = #{index} <: 32'd#{depth};"
      step[:ff] << "if #{index} >= 32'd#{depth} {\n o_error = 1;\n st = 0;\n } else {\n st = #{nxt};\n }"
    when "br", "condbr", "ret"
      jumps << [step, label, i]
    else
      refuse "instruction #{i[0]}"
    end
    states << step
  end
end

# The assignments of the phis of `to` on the edge from `from` (non-blocking, so they are parallel), then the jump.
edge = lambda do |from, to|
  copies = blocks.fetch(to).select { |i| i[0] == "phi" }.map do |phi|
    arm = phi.drop(3).find { |a| a[0] == from } or refuse("phi without an arm for block #{from}")
    "#{values[phi[1]][0]} = #{resize.call(arm[1], values[phi[1]][1])};"
  end
  (copies + ["st = #{entry.fetch(to)};"]).join("\n ")
end
jumps.each do |step, label, i|
  step[:ff] << case i[0]
               when "br" then edge.call(label, i[1])
               when "condbr" then "if #{operand.call(i[1])} {\n #{edge.call(label, i[2])}\n } else {\n #{edge.call(label, i[3])}\n }"
               else [("o_result = #{resize.call(i[1], ret_width)};" if ret_width > 0), "o_done = 1;", "st = 0;"].compact.join("\n ")
               end
end

name = opts["module"] || opts["top"]
ports = ["i_clk: input clock", "i_rst: input reset", "i_start: input logic", "o_done: output logic", "o_error: output logic"]
ports << "o_result: output logic<#{ret_width}>" if ret_width > 0
scalars.each { |n, w| ports << "i_#{n}: input logic<#{w}>" }
pointers.each_value do |n, (w, _)|
  ports += ["o_#{n}_addr: output logic<#{abits}>", "i_#{n}_rdata: input logic<#{w}>",
            "o_#{n}_we: output logic", "o_#{n}_wdata: output logic<#{w}>"]
end
sbits = states.size.bit_length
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
out << "            #{sbits}'d0: {\n if i_start {\n o_done = 0;\n o_error = 0;\n st = #{entry.fetch(blocks.keys.first)};\n }\n }\n"
states.each_with_index { |s, n| out << "            #{sbits}'d#{n + 1}: {\n #{s[:ff].join("\n ")}\n }\n" }
out << "            default: {\n st = 0;\n }\n            }\n        }\n    }\n}\n"
puts out
