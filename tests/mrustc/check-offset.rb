#!/usr/bin/env ruby
require_relative "../../scripts/monomir-scalarize"
require_relative "../../scripts/monomir-offset"

sub = "\t\tCALL var0 = \"unchecked_sub\"<isize,>(+0 isize, arg0, ) goto 1 else 3"
offset = "\t\tCALL var1 = \"offset\"<*const Pair,isize,>(arg1, var0, ) goto 2 else 3"
base = {"0" => sub, "1" => offset, "2" => "\t\tRETURN", "3" => "\t\tDIVERGE"}
blocks = base.dup
abort "missing scale" unless MonomirOffset.fold(blocks) == {"1" => true}
abort "wrong index" unless blocks == base.merge("0" => "\t\tASSIGN var0 = =arg0;\n\t\tGOTO 1")
[base.merge("0" => sub.sub("unchecked", "wrapping")),
 base.merge("0" => sub.sub("+0", "+1")),
 base.merge("0" => sub.gsub("isize", "i32")),
 base.merge("1" => offset.sub("isize", "usize")),
 base.merge("2" => "\t\tASSIGN var2 = &var0;\n\t\tRETURN"),
 base.merge("2" => "\t\tGOTO 1"),
 base.merge("3" => "\t\tRETURN")].each do |input|
  blocks = input.dup
  abort "unsafe scale change" unless MonomirOffset.fold(blocks).empty? && blocks == input
end
puts "ok   backward pointer offsets"
