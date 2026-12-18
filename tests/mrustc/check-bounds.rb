#!/usr/bin/env ruby
require_relative "../../scripts/monomir-scalarize"

locals = [["var0", "bool"], ["var1", "usize"], ["var2", "bool"]]
check = lambda do |cfg, id, expected|
  blocks = cfg.transform_values { |lines| lines.map { |line| "\t\t#{line}" }.join("\n") }
  MonomirScalarize.simplify_bounds(blocks, locals, ["usize"])
  unless blocks[id].include?("ASSIGN var2 = true;") == expected
    abort "unexpected unsigned bound on #{id}: #{blocks.inspect}"
  end
end
branch = {"0" => ["ASSIGN var0 = BINOP arg0 < 16 usize;", "IF var0 goto 1 else 2"],
          "1" => ["ASSIGN var2 = BINOP arg0 < 16 usize;", "RETURN"],
          "2" => ["ASSIGN var2 = BINOP arg0 < 16 usize;", "RETURN"]}
check.call(branch, "1", true)
check.call(branch, "2", false)
same = branch["0"].first
check.call(branch.merge("0" => [same, "IF var0 goto 1 else 1"]), "1", false)
check.call(branch.merge("0" => [same, "ASSIGN arg0 = 20 usize;", branch["0"].last]), "1", false)
check.call(branch.merge("1" => ["ASSIGN (*var3) = 20 usize;"] + branch["1"]), "1", false)
check.call(branch.merge("1" => ["CALL var1 = opaque() goto 2 else 3"], "3" => ["DIVERGE"]), "2", false)

join = {"0" => ["IF var0 goto 1 else 2"],
        "1" => ["ASSIGN var1 = BINOP arg0 & 7 usize;", "GOTO 3"],
        "2" => ["ASSIGN var1 = BINOP arg0 & 15 usize;", "GOTO 3"],
        "3" => ["ASSIGN var2 = BINOP var1 < 16 usize;", "RETURN"]}
check.call(join, "3", true)
check.call(join.merge("3" => ["ASSIGN var2 = BINOP var1 < 8 usize;", "RETURN"]), "3", false)
check.call(join.merge("2" => ["ASSIGN var1 = =arg0;", "GOTO 3"]), "3", false)
check.call(join.merge("3" => [join["3"].first, "GOTO 4"], "4" => ["GOTO 3"]), "3", false)
check.call(join.merge("1" => ["ASSIGN var1 = BINOP arg0 & 7 usize;", "CALL var3 = opaque() goto 3 else 2"]), "3", false)
puts "ok   unsigned bounds across branches and joins"
