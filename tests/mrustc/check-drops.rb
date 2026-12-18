#!/usr/bin/env ruby
require_relative "../../scripts/monomir-drops"

types = {"Outer" => {drop: "outer", fields: [{type: "Item", off: 8}, {type: "Item", off: 0}]},
         "Item" => {drop: "item", fields: []}}
body = "\t0: {\n\t\tASSIGN RETURN = ( );\n\t\tDROP (*arg0).0;\n\t\tDROP (*arg0).1;\n\t\tRETURN\n\t}"
plan = lambda do |code|
  MonomirDrops.plans([{header: "outer(&move Outer): ()", body: code}], types)
end
expected = [["item", 8], ["item", 0]]
abort "changed field order" unless MonomirDrops.expand(plan.call(body), "outer") == expected
[body.sub(".1;", ".1 IF df0;"), body.sub(".1;", ".2;"), body.sub("DROP", "DROP SHALLOW")].each do |other|
  abort "unsafe drop" unless plan.call(other).empty?
end
types["Outer"][:tag] = true
abort "enum drop" unless plan.call(body).empty?
puts "ok   field drops"
