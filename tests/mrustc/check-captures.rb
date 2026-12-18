#!/usr/bin/env ruby
require_relative "../../scripts/monomir-loops"

types = {
  "Outer" => { fields: [{ type: "&Record" }, { type: "&mut Inner" }] },
  "Inner" => { fields: [{ type: "&u32" }] }
}
make = "\t\tASSIGN var5 = MAKEDST var4, ADDROF table;"
caller = <<~MIR.lines.map { |l| "\t\t" + l }.join
  ASSIGN var2 = &mut arg0;
  ASSIGN var3 = { arg1, var2, }: Outer;
  ASSIGN var4 = &mut var3;
  ASSIGN var5 = MAKEDST var4, ADDROF table;
MIR
callee = <<~MIR.lines.map { |l| "\t\t" + l }.join
  ASSIGN var7 = &mut (*(*arg1).1);
  ASSIGN var8 = =(*arg1).0;
  ASSIGN var9 = &(*(*var7).0);
  ASSIGN var10 = =(*var9);
  DROP var7;
  DROP arg1;
MIR
split = lambda do |body, code, layouts|
  MonomirLoops.split_captures(body, make, "var4", "&mut Outer", code, layouts, "arg1")
end
params, args, rewritten = split.call(caller, callee, types)
abort "capture ABI" unless params == "&Record, &u32" && args == "arg1, arg0.0"
abort "capture reads" unless rewritten == "\t\tASSIGN var8 = =arg1;\n\t\tASSIGN var9 = =arg2;\n\t\tASSIGN var10 = =(*var9);\n"
[caller + "\t\tDROP arg0;\n", caller.sub("&mut arg0", "&mut var0")].each do |other|
  abort "escaped environment" if split.call(other, callee, types)
end
["ASSIGN (*var7).0 = =var9;", "ASSIGN var6 = &(*arg1).0;"].each do |use|
  abort "unrecognized use" if split.call(caller, callee + "\t\t#{use}\n", types)
end
types["Inner"][:fields][0][:type] = "&mut u32"
abort "mutable capture" if split.call(caller, callee, types)
puts "ok   nested shared captures"
