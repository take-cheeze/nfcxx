#!/usr/bin/env ruby
require_relative "../../scripts/monomir-loads"

types = {"Row" => {fields: [{type: "u64", off: 0}, {type: "u64", off: 8}]}}
locals = [["var0", "u64"], ["var1", "u64"]]
input = {"0" => "\t\tASSIGN var0 = =(*arg0).0;\n\t\tGOTO 1",
         "1" => "\t\tASSIGN var1 = =(*arg0).0;\n\t\tRETURN"}
reuse = lambda do |blocks, param, layout|
  out = blocks.dup
  MonomirLoads.reuse(out, locals, [param], layout)
  out
end
abort "missing reuse" unless reuse.call(input, "&Row", types)["1"].include?("=var0;")
abort "mutable argument" unless reuse.call(input, "&mut Row", types) == input
["ASSIGN var2 = &mut var0;", "ASSIGN arg0 = =arg1;", "CALL var3 = opaque() goto 1 else 2"].each do |line|
  blocks = input.merge("0" => input["0"].sub("GOTO 1", line))
  abort "unsafe reuse" unless reuse.call(blocks, "&Row", types) == blocks
end
types["Row"][:fields][1][:type] = "Cell"
abort "interior mutability" unless reuse.call(input, "&Row", types) == input
puts "ok   shared field loads"
