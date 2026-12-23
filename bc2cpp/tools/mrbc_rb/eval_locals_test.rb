# frozen_string_literal: true

# The opt-in second argument of eval (MrbcRb.eval_locals: with_options(eval_locals: true), `mrbc_rb --eval-locals`). Off,
# the source is compiled as it is (golden_test.rb checks those bytes against the fork's mrbc). On, a call of eval without
# a receiver and with one argument compiles to exactly the bytes of the same call with a Hash of the local variables
# bound before it, and every other call is unchanged.
#   bundle exec ruby bc2cpp/tools/mrbc_rb/eval_locals_test.rb      (no oracle needed)

require_relative 'mrbc_rb'

failures = 0
checks = 0
check = lambda do |ok, what|
  checks += 1
  next if ok

  failures += 1
  puts "FAIL #{what}"
end

on = ->(src) { MrbcRb.with_options(eval_locals: true) { MrbcRb.compile(src, 't.rb') } }
off = ->(src) { MrbcRb.compile(src, 't.rb') }
rewritten = ->(src) { MrbcRb.with_options(eval_locals: true) { MrbcRb.eval_locals(src) } }

# On: the call gets the locals bound so far in its scope, the enclosing blocks' included; nothing bound later.
same_as_written = {
  "def m(actor)\n  eval(\"actor.name\")\nend\n" => "def m(actor)\n  eval(\"actor.name\", {actor: actor})\nend\n",
  "def m(a, b = 1, *c, k: 2, &blk)\n  eval(s)\nend\n" =>
    "def m(a, b = 1, *c, k: 2, &blk)\n  eval(s, {a: a, b: b, c: c, k: k, blk: blk})\nend\n",
  "def m(actor)\n  (1..4).each { |i| x = eval(\"actor.armor\#{i}_id\") }\nend\n" =>
    "def m(actor)\n  (1..4).each { |i| x = eval(\"actor.armor\#{i}_id\", {actor: actor, i: i, x: x}) }\nend\n",
  "def m\n  n = 1\n  r = eval formula\n  later = 2\n  r\nend\n" => "def m\n  n = 1\n  r = eval formula, {n: n, r: r}\n  later = 2\n  r\nend\n",
  "a, b = 1, 2\neval(s)\n" => "a, b = 1, 2\neval(s, {a: a, b: b})\n",
  "x = 1\ndef m\n  eval(s)\nend\n" => "x = 1\ndef m\n  eval(s)\nend\n", # a def does not see the program's locals
  "x = 1\nclass C\n  y = 2\n  eval(s)\nend\n" => "x = 1\nclass C\n  y = 2\n  eval(s, {y: y})\nend\n",
  "x = 1\nf = ->(y) { eval(s) }\n" => "x = 1\nf = ->(y) { eval(s, {x: x, f: f, y: y}) }\n",
  "[1].each { eval(s, _1) }\n" => "[1].each { eval(s, _1) }\n"
}
same_as_written.each do |src, written|
  check.call(rewritten.call(src) == written, "the rewrite of #{src.inspect}: #{rewritten.call(src).inspect}")
  check.call(on.call(src) == off.call(written), "the bytes of #{src.inspect}")
end

# On: what is not `eval(one argument)` of self is left alone.
["eval(s)\n", "def m(a)\n  obj.eval(s)\nend\n", "def m(a)\n  eval(s, b)\nend\n", "def m(a)\n  eval(*s)\nend\n",
 "def m(a)\n  eval(s) { 1 }\nend\n", "def m(a)\n  instance_eval(s)\nend\n", "def m(a)\n  evaluate(s)\nend\n",
 "def m(a)\n  eval\nend\n"].each do |src|
  check.call(rewritten.call(src) == src, "unchanged: #{src.inspect}")
  check.call(on.call(src) == off.call(src), "the bytes of the unchanged #{src.inspect}")
end

# Off: nothing changes.
src = "def m(actor)\n  eval(\"actor.name\")\nend\n"
check.call(MrbcRb.eval_locals(src) == src, 'off, the source is as written')

# Bytes, not characters: text before the call that takes several bytes does not move the insertion.
wide = "def m(a)\n  s = \"\u3042\u3000\"\n  eval(s)\nend\n"
check.call(rewritten.call(wide) == "def m(a)\n  s = \"\u3042\u3000\"\n  eval(s, {a: a, s: s})\nend\n", 'multi-byte text before the call')

puts "eval_locals_test: #{checks} checks, #{failures} failures"
exit(failures.zero? ? 0 : 1)
