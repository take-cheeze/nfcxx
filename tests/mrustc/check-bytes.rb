#!/usr/bin/env ruby
require_relative "../../scripts/monomir-scalarize"
require_relative "../../scripts/monomir-bytes"

locals = [["var0", "u32"], ["var1", "[u8; 4]"], ["var2", "u8"], ["var3", "u32"],
          ["var4", "u32"], ["var5", "u32"], ["var6", "u32"]]
source = {"0" => "\t\tASSIGN var0 = BINOP arg0 & 255 u32;\n\t\tCALL var1 = \"transmute\"<u32,[u8; 4],>(var0, ) goto 1 else 6",
          "5" => "\t\tASSIGN RETURN = =var6;\n\t\tRETURN", "6" => "\t\tDIVERGE"}
4.times do |i|
  source[(i+1).to_s] = [
    "ASSIGN var2 = =var1[#{i}];",
    "ASSIGN var3 = =var6;",
    "ASSIGN var4 = CAST var2 as u32;",
    "ASSIGN var5 = BINOP var3 + var4;",
    "CALL var6 = \"wrapping_mul\"<u32,>(var5, 65537 u32, ) goto #{i+2} else 6"
  ].map { |line| "\t\t#{line}" }.join("\n")
end
fold = lambda do |blocks|
  bounds = {}
  MonomirScalarize.simplify_bounds(blocks, locals, ["u32"], bounds)
  MonomirBytes.fold(blocks, locals, bounds)
  blocks
end
result = fold.call(source.dup)
abort "lost low byte" unless result["1"].include?("=var1[0]")
abort "missed wrapping product" unless result["1"].include?("262145 u32, ) goto 5")
abort "missed known zero" unless result["2"].include?("= 0 u8;")
wide = source.merge("0" => source["0"].sub("255", "16777216"))
abort "lost high byte" unless fold.call(wide.dup) == wide
escaped = source.merge("5" => "\t\tASSIGN var7 = &var1;\n" + source["5"])
abort "escaped array" unless fold.call(escaped.dup) == escaped
observed = source.merge("5" => source["5"].sub("var6", "var3"))
abort "observable intermediate" unless fold.call(observed)["1"] == source["1"]
branch = source.merge("7" => source["0"], "0" => "\t\tIF var9 goto 7 else 2")
abort "alternate entry" unless fold.call(branch.dup) == branch
puts "ok   bounded integer bytes and wrapping products"
