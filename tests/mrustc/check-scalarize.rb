#!/usr/bin/env ruby
require_relative "../../scripts/monomir-scalarize"

types = {
  "Choice" => { tag: true, fields: [{ type: "()" }, { type: "Item" }] },
  "Item" => { fields: [{ type: "u64" }] }
}
body = <<~MIR.gsub(/^  /, "\t").gsub(/^/, "\t")
    let var0: Choice;
    let var1: Choice;
    let var2: u64;
    let var3: &mut Range;
    let var4: u64;
    0: {
      IF arg0 goto 1 else 2
    }
    1: {
      ASSIGN var2 = 42 u64;
      ASSIGN var0 = ENUM Choice 1 { var2, };
      GOTO 3
    }
    2: {
      ASSIGN var0 = ENUM Choice 0 { };
      GOTO 3
    }
    3: {
      DROP var3;
      ASSIGN var1 = =var0;
      SWITCH var1 { 4, 5 }
    }
    4: {
      RETURN
    }
    5: {
      ASSIGN var4 = =var1@1 .0;
      RETURN
    }
MIR
out = MonomirScalarize.run(body, types)
abort "aggregate left in loop" if out.match?(/ENUM|SWITCH|@1/)
abort "payload lost" unless out.include?("ASSIGN var1 = =var2;") && out.include?("ASSIGN var4 = =var1;")
%w[4 5].each do |arm|
  abort "missing direct edge" unless out.include?("DROP var3;\n\t\tGOTO #{arm}\n")
end

# An escape, intervening read, or nontrivial drop prevents threading.
[body.sub("=var1@1 .0", "&var1"),
 body.sub("GOTO 3", "ASSIGN var4 = =var1@1 .0;\n\t\tGOTO 3"),
 body.sub("&mut Range", "Guard"),
 body.sub("=var1@1 .0", "=var1")].each do |unsafe|
  abort "unsafe scalar replacement" unless MonomirScalarize.run(unsafe, types) == unsafe
end
puts "ok   enum scalar replacement"

# For slice iteration the copy occurs on each incoming edge and the
# payload is a reference. The dereference must survive scalar replacement.
edges = body.sub("let var2: u64", "let var2: &u64")
            .sub("var2 = 42 u64", "var2 = &arg1")
            .sub("=var1@1 .0", "=(*var1@1 .0)")
            .sub("\t\tDROP var3;\n\t\tASSIGN var1 = =var0;\n", "")
            .gsub("GOTO 3", "DROP var3;\n\t\tASSIGN var1 = =var0;\n\t\tGOTO 3")
refs = types.merge("Item" => { fields: [{ type: "&u64" }] })
out = MonomirScalarize.run(edges, refs)
abort "reference copy left" if out.match?(/ENUM|SWITCH|@1/)
abort "reference read lost" unless out.include?("let var1: &u64;") && out.include?("=(*var1);")
abort "edge drops lost" unless out.scan("DROP var3;").size == 2
unsafe = edges.sub("DROP var3;", "DROP var4;")
abort "moved across drop" unless MonomirScalarize.run(unsafe, refs) == unsafe
puts "ok   slice iteration"

blocks = {
  "0" => "IF arg0 goto 1 else 3",
  "1" => "ASSIGN var1 = 1 u64;\nGOTO 2",
  "2" => "CALL var2 = panic(var1, ) goto 4 else 4",
  "3" => "ASSIGN var3 = 1 u64;\nIF arg1 goto 3 else 4",
  "4" => "DROP var3;\nRETURN"
}
sites = MonomirScalarize.clear_sites(blocks)
abort "wrong clear sites" unless sites == { "var1" => "1", "var2" => "2" }
[
  blocks.merge("0" => "ASSIGN var5 = &var1;\nIF arg0 goto 1 else 3"),
  blocks.merge("3" => "GOTO 2"),
  blocks.merge("3" => "UNKNOWN"),
  blocks.merge("4" => "GOTO 1")
].each do |cfg|
  abort "unsafe deferred clear" if MonomirScalarize.clear_sites(cfg).key?("var1")
end
puts "ok   deferred local initialization"

literal = "ASSIGN var0 = [ arg0, var1, ];\nRETURN"
abort "dead array clear kept" unless MonomirScalarize.full_array_write?(literal, "var0", "[u64; 2]")
[literal.sub("var1", "var0"), literal.sub("var1, ", ""), "ASSIGN var2 = &var0;\n#{literal}"].each do |text|
  abort "live array clear lost" if MonomirScalarize.full_array_write?(text, "var0", "[u64; 2]")
end
puts "ok   full array initialization"
