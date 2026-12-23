#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Random programs of macros, repeats and conditionals, for qbe-as-check.rb: tests/qbe-as/macros.rb DIR COUNT SEED
require "fileutils"
dir, count, seed = ARGV
srand(seed.to_i)
FileUtils.mkdir_p(dir)

def ex(d = 2)
  return %w[0 1 2 3 7 -1 n i].sample if d.zero? || rand < 0.3
  case rand(6)
  when 0 then "(#{ex(d - 1)}#{%w[+ - * | & ^ << >>].sample}#{rand(5)})"
  when 1 then "#{ex(d - 1)}#{%w[== != < <= > >= <> && ||].sample}#{ex(d - 1)}"
  when 2 then "(#{ex(d - 1)}#{%w[== != < <= > >= && ||].sample}#{ex(d - 1)})"
  when 3 then "!#{ex(0).delete("-")}"
  when 4 then "~#{ex(0)}"
  else "#{ex(d - 1)}#{%w[+ - * / %].sample}#{rand(1..4)}"
  end
end

ARGUMENTS = ["1", "2", "x", '"y z"', '"1,2"', "n", "(n+1)", '""', "a.b", '"q""r"', "n==3", "[1,2]"].freeze
def comma = [",", ", ", " ,"].sample

def ref(ps) # a parameter, in the ways a body may have it
  return "k" if ps.empty?
  a = ps.sample
  ["\\#{a}", "\\#{a}\\()", "\\#{a}\\()1", "&#{a}&", "\\@", "\\#{a}"].sample
end

def statement(ps, d, in_macro)
  case rand(14)
  when 0, 1 then ".byte (#{ex})&255"
  when 2, 3 then ".ascii \"<#{ref(ps)}|#{ref(ps)}>\""
  when 4 then ".if #{ex}\n#{block(ps, d - 1, in_macro)}#{".else\n#{block(ps, d - 1, in_macro)}" if rand < 0.5}.endif"
  when 5 then ".rept #{rand(4)}\n#{block(ps, d - 1, false)}.endr"
  when 6
    v = %w[r s].sample
    ".irp #{v}, #{Array.new(rand(4)) { ARGUMENTS.sample }.join(comma)}\n#{block(ps + [v], d - 1, false)}.endr"
  when 7 then ".irpc t,#{%w[abc 1 0x].sample}\n#{block(ps + ["t"], d - 1, false)}.endr"
  when 8 then ".ifc #{ref(ps)},#{%w[1 x y].sample}\n#{block(ps, d - 1, in_macro)}.endif"
  when 9 then ".if#{%w[b nb].sample} #{ref(ps)}\n#{block(ps, d - 1, in_macro)}.endif"
  when 10 then "i = i+1"
  when 11 then in_macro ? ".if #{ex}\n.exitm\n.endif" : ".byte 1; .byte 2"
  when 12 then $macros.empty? ? ".byte 3" : call
  else ".if#{%w[def ndef].sample} #{%w[n nope i].sample}\n.byte 4\n.elseif #{ex}\n.byte 5\n.endif"
  end
end

def call
  m, ps = $macros.sample
  a = Array.new(rand(ps.size + 1)) { ARGUMENTS.sample }
  a[-1] = "#{ps[a.size - 1]}=#{ARGUMENTS.sample}" if a.any? && rand < 0.3
  "#{rand < 0.1 ? m.upcase : m} #{a.join(comma)}"
end

def block(ps, d, in_macro) = d.negative? ? ".byte 9\n" : "#{Array.new(rand(1..3)) { statement(ps, d, in_macro) }.join("\n")}\n"

count.to_i.times do |k|
  $macros = []
  s = +"\t.data\nn=3\ni=0\n"
  rand(1..3).times do |j|
    ps = %w[a b c dd].sample(rand(4))
    body = block(ps, 2, true)
    vararg = !ps.empty? && rand < 0.2
    formals = ps.each_with_index.map { |f, i| vararg && i == ps.size - 1 ? "#{f}:vararg" : rand < 0.3 ? "#{f}=#{ARGUMENTS.sample}" : f }
    s << ".macro m#{j} #{formals.join([",", " ", ", "].sample)}\n#{body}.endm\n"
    $macros << ["m#{j}", ps]
  end
  rand(2..5).times { s << call << "\n" }
  s << block([], 2, false)
  File.write("#{dir}/#{k}.s", s)
end
