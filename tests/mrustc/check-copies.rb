#!/usr/bin/env ruby
require_relative "../../scripts/monomir-copies"

body = "\t\tASSIGN RETURN = ENUM Choice 1 { arg0, var1, };\n\t\tRETURN\n"
slot = '(store unsigned_long $"retval" (const unsigned_long 1))'
copy = '(copy 40 %0 $"retval")'
block = [slot, copy, "(return)"]
run = lambda do |stmts, text, size|
  MonomirCopies.forward(stmts, text, size, "Choice", [["var1", "u64"]], ["u64"])
end
stmts = block * 2
run.call(stmts, body * 2, 40)
expected = ['(store unsigned_long %0 (const unsigned_long 1))', "(return)"] * 2
abort "missed direct return" unless stmts == expected

[[block, body.sub("var1", "(*var1)")],
 [block, body.sub("arg0", "var2")],
 [block, body.sub("RETURN\n", "DROP var1;\n\t\tRETURN\n")],
 [block, body + "\t\tRETURN\n"],
 [block, body.sub("Choice", "Other")],
 [block + ["(eval (call void %0))"], body],
 [[slot, copy, "(goto 3)"], body]].each do |original, text|
  stmts = original.dup
  run.call(stmts, text, 40)
  abort "unsafe direct return" unless stmts == original
end
small = [slot, copy.sub("40", "16"), "(return)"]
stmts = small.dup
run.call(stmts, body, 16)
abort "small return" unless stmts == small
puts "ok   direct aggregate returns"
