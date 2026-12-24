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
out = MonomirScalarize.scalarize_enums(body, types)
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
  abort "unsafe scalar replacement" unless MonomirScalarize.scalarize_enums(unsafe, types) == unsafe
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
out = MonomirScalarize.scalarize_enums(edges, refs)
abort "reference copy left" if out.match?(/ENUM|SWITCH|@1/)
abort "reference read lost" unless out.include?("let var1: &u64;") && out.include?("=(*var1);")
abort "edge drops lost" unless out.scan("DROP var3;").size == 2
unsafe = edges.sub("DROP var3;", "DROP var4;")
abort "moved across drop" unless MonomirScalarize.scalarize_enums(unsafe, refs) == unsafe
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

linear = <<~MIR.gsub(/^  /, "\t").gsub(/^/, "\t")
  let var0: [u64; 2];
  let var1: u64;
  let var2: usize;
  0: {
    ASSIGN var1 = BINOP arg0 + 1 u64;
    ASSIGN var0 = [ arg0, var1, ];
    ASSIGN var2 = BINOP arg1 % 2 usize;
    ASSIGN RETURN = =var0[var2];
    RETURN
  }
MIR
args = %w[u64 usize]
folded = MonomirScalarize.fold_linear_arrays(linear, args)
abort "array not folded" unless folded.include?("RETURN = BINOP arg0 + var2;") && !folded.include?("var0")
[linear.sub("% 2", "% 3"), linear.sub("+ 1", "+ 7"),
 linear.sub("RETURN = =", "RETURN = &"), linear.sub("arg0, var1", "var1, arg0")].each do |other|
  abort "unsafe array fold" unless MonomirScalarize.fold_linear_arrays(other, args) == other
end
puts "ok   bounded linear array"

def spill(cfg)
  locals = [["var0", "u64"], ["var1", "&u64"]]
  MonomirScalarize.spill_final_borrows(cfg, locals, MonomirScalarize.successors_for(cfg))
  cfg
end
borrow = "\t\tASSIGN var1 = &var0;\n"
loop_cfg = { "0" => "IF arg0 goto 0 else 1", "1" => borrow + "GOTO 2", "2" => "RETURN" }
abort "final borrow not split" unless spill(loop_cfg.dup)["1"].include?("ASSIGN var2 = =var0;")
[loop_cfg.merge("2" => "GOTO 1"), loop_cfg.merge("2" => "ASSIGN RETURN = =var0;\nRETURN"),
 loop_cfg.merge("0" => borrow + "GOTO 1")].each do |cfg|
  abort "unsafe spill" unless spill(cfg.dup) == cfg
end
puts "ok   final shared borrow"

copy = ['(copy 32 $"retval" $"var2")', '(copy 32 %0 $"retval")', '(return)']
result = "\tlet var2: Entry;\n\t\tASSIGN var2 = ENUM Entry 0 { var1, };\n\t\tASSIGN RETURN = =var2;\n"
write = '(store unsigned_char $"var2" (const unsigned_char 0))'
ir = [write] + copy
MonomirScalarize.forward_return(ir, 32, result, "Entry")
abort "return buffer not forwarded" unless ir == [write.sub('$"var2"', "%0"), "(return)"]
ir = [write] + copy
MonomirScalarize.forward_return(ir, 32, result + "\t\tASSIGN var3 = &var2;\n", "Entry")
abort "escaped source forwarded" unless ir == [write, '(copy 32 %0 $"var2")', "(return)"]
ir = copy.dup.insert(1, "(label \"1\")")
MonomirScalarize.forward_return(ir, 32, result, "Entry")
abort "cross-block return forwarded" unless ir.size == 4
puts "ok   return buffers"

enum_types = { "E" => { fields: [{ off: 0 }], tag: { field: 0, sub: "", arms: [{ val: '"\\x00"' }] } } }
enum_locals = [["var0", "E"], ["var1", "E"]]
cfg = {
  "0" => "IF arg0 goto 1 else 2",
  "1" => "ASSIGN var0 = ENUM E 0 { };\nGOTO 3",
  "2" => "DROP var0 IF df0;\nASSIGN var0 = =var1;\nGOTO 3",
  "3" => "ASSIGN RETURN = =var0;\nRETURN"
}
dead = lambda do |blocks, types|
  succ = MonomirScalarize.successors_for(blocks)
  MonomirScalarize.overwritten_enums(blocks, succ, enum_locals, types).keys
end
abort "missed branch writes" unless dead.call(cfg, enum_types) == ["var0"]
["GOTO 3", "ASSIGN var0 = =var0;\nGOTO 3", "ASSIGN var2 = &var0;\nGOTO 3"].each do |other|
  abort "unsafe enum clear removal" unless dead.call(cfg.merge("2" => other), enum_types).empty?
end
with_drop = { "E" => enum_types["E"].merge(drop: "drop_entry") }
abort "ignored drop glue" unless dead.call(cfg, with_drop).empty?
niche = { "E" => enum_types["E"].merge(tag: enum_types["E"][:tag].merge(arms: [{ val: "*" }])) }
abort "ignored niche" unless dead.call(cfg, niche).empty?
puts "ok   tagged local initialization"

cast = 'CALL var0 = "transmute"<u64,[u8; 8],>(arg1, ) goto 1 else 2'
abort "missed full transmute" unless MonomirScalarize.full_array_write?(cast, "var0", "[u8; 8]")
abort "wrong transmute width" if MonomirScalarize.full_array_write?(cast.sub("u64", "u32"), "var0", "[u8; 8]")
puts "ok   array transmute"

entry = { fields: [{ type: "Variant", off: 0 }] }
layout = { "Variant" => { fields: [{ type: "Payload", off: 8 }] }, "Payload" => { size: 19 } }
start = lambda do |args|
  MonomirScalarize.enum_clear_start(entry, 0, args, "var0", [["var1", "Payload"]], layout)
end
abort "partial payload word skipped" unless start.call(["var1"]) == 24
abort "self copy" unless start.call(["var0"]) == 8
abort "multiple operands" unless start.call(["var1", "var2"]) == 8
layout["Variant"][:fields][0][:off] = 16
abort "gap before payload" unless start.call(["var1"]) == 8
puts "ok   enum payload clears"

pair_types = { "Pair" => { fields: [{ type: "u64", off: 0 }, { type: "u64", off: 8 }] } }
pair = <<~MIR.gsub(/^  /, "\t").gsub(/^/, "\t")
    let var1: Pair;
    let var2: &mut Pair;
    let var3: u64;
    0: {
      ASSIGN var1 = { arg0, 42 u64, }: Pair;
      ASSIGN var2 = &mut var1;
      ASSIGN var3 = =(*var2).0;
      CALL (*var2).0 = "unchecked_add"<u64,>(var3, 1 u64, ) goto 1 else 2
    }
    1: {
      ASSIGN var3 = =(*var2).1;
      DROP var2;
      DROP var1;
      RETURN
    }
    2: {
      DIVERGE
    }
MIR
split = MonomirScalarize.scalarize_pairs(pair, pair_types)
abort "pair initialization" unless split.include?("ASSIGN var1 = =arg0;\n\t\tASSIGN var2 = 42 u64;")
abort "pair accesses" unless split.include?("CALL var1 =") && split.include?("ASSIGN var3 = =var2;") && !split.include?("(*var2)")
["ASSIGN var4 = &var1;", "ASSIGN var4 = =var2;", "ASSIGN (*var2).1 = =var3;"].each do |use|
  escaped = pair.sub("DROP var2;", use)
  abort "unsafe pair rewrite" unless MonomirScalarize.scalarize_pairs(escaped, pair_types) == escaped
end
pair_types["Pair"][:drop] = "drop_pair"
abort "pair with drop" unless MonomirScalarize.scalarize_pairs(pair, pair_types) == pair
puts "ok   integer pairs"

locals = [["var1", "Choice"], ["var2", "Choice"], ["var3", "u64"]]
moves = "\t\tASSIGN var2 = =var1;\n\t\tASSIGN var3 = 0 u64;\n"
join = moves + "\t\tSWITCH var2 { 4, 5 }"
arms = {
  "0" => "\t\tASSIGN var1 = ENUM Choice 0 { };\n\t\tGOTO 3",
  "1" => "\t\tASSIGN var1 = ENUM Choice 1 { var3, };\n\t\tSETFLAG df0 = 1;\n\t\tGOTO 3",
  "2" => "\t\tGOTO 3",
  "3" => join
}
threaded = arms.dup
MonomirScalarize.thread_enum_moves(threaded, locals)
%w[0 1].each do |arm|
  want = arms[arm].sub("\t\tGOTO 3", moves + "\t\tGOTO #{4 + arm.to_i}")
  abort "wrong enum edge" unless threaded[arm] == want
end
abort "unknown predecessor" unless threaded["2"] == arms["2"] && threaded["3"] == join
[join.sub("var3", "var2"), join.sub("SWITCH var2", "SWITCH var1"),
 join.sub("ASSIGN var3 = 0 u64;", "DROP var2;")].each do |changed|
  blocks = arms.merge("3" => changed)
  MonomirScalarize.thread_enum_moves(blocks, locals)
  abort "unsafe enum edge" unless blocks == arms.merge("3" => changed)
end
puts "ok   enum move edges"

locals = [["var1", "Choice"], ["var2", "Choice"], ["var3", "u64"], ["var4", "&mut Foo"]]
move = "\t\tASSIGN var1 = ENUM Choice 1 { var3, };\n\t\tDROP var4;\n\t\tASSIGN var2 = =var1;\n\t\tGOTO 3"
test = "\t\tSWITCH var2 { 4, 5 }"
blocks = {"0" => move, "3" => test}
MonomirScalarize.thread_enum_moves(blocks, locals)
abort "moved tag" unless blocks == {"0" => move.sub("GOTO 3", "GOTO 5"), "3" => test}
[[move.sub("DROP var4", "DROP var3"), test], [move, test.sub("var2", "var1")],
 [move, "\t\tDROP var4;\n" + test]].each do |pred, join|
  blocks = {"0" => pred, "3" => join}
  MonomirScalarize.thread_enum_moves(blocks, locals)
  abort "unsafe moved tag" unless blocks == {"0" => pred, "3" => join}
end

cond = "\t\tASSIGN var2 = UNIOP ! var1;\n\t\tIF var2 goto 1 else 2"
bools = [["var1", "bool"], ["var2", "bool"]]
blocks = {"0" => cond}
MonomirScalarize.branch_on_input(blocks, bools)
abort "negated branch" unless blocks["0"] == cond.sub("IF var2 goto 1 else 2", "IF var1 goto 2 else 1")
[[cond.gsub("var1", "var2"), bools], [cond, [["var1", "u64"], ["var2", "u64"]]],
 [cond.sub("IF", "ASSIGN var1 = false;\n\t\tIF"), bools]].each do |text, types|
  blocks = {"0" => text}
  MonomirScalarize.branch_on_input(blocks, types)
  abort "unsafe negated branch" unless blocks["0"] == text
end
puts "ok   moved tags and boolean branches"

scan = {"0" => "\t\tCALL var1 = \"cttz_nonzero\"<u64,>(var0, ) goto 1 else 2",
        "1" => "\t\tASSIGN var2 = CAST var1 as usize;\n\t\tASSIGN var3 = BINOP var2 / 8 usize;\n\t\tRETURN",
        "2" => "\t\tDIVERGE"}
blocks = scan.dup
abort "missing byte scan" unless MonomirScalarize.byte_scans(blocks) == {"0" => true}
abort "extra division" unless blocks["1"] == scan["1"].sub("BINOP var2 / 8 usize", "=var2")
[scan.merge("2" => "\t\tGOTO 1"),
 scan.merge("0" => scan["0"].sub("_nonzero", "")),
 scan.merge("1" => scan["1"].sub("8 usize", "4 usize")),
 scan.merge("1" => scan["1"].sub("RETURN", "ASSIGN var4 = =var1;\n\t\tRETURN"))].each do |input|
  blocks = input.dup
  abort "unsafe byte scan" unless MonomirScalarize.byte_scans(blocks).empty? && blocks == input
end
puts "ok   byte scans"

# A user dispatcher with reversed variant order and no function-item argument.
dispatcher = <<~MIR.gsub(/^  /, "\t").gsub(/^/, "\t")
  let var8: ();
  let var7: u64;
  0: {
    SWITCH arg0 { 3, 9 }
  }
  3: {
    DIVERGE
  }
  9: {
    ASSIGN var8 = ( );
    CALL var7 = run_job(arg1, var8, ) goto 5 else 3
  }
  5: {
    ASSIGN RETURN = =var7;
    RETURN
  }
MIR
layout = {"Action" => {tag: true, fields: [{type: "Value"}, {type: "()"}]}}
summarize = lambda do |body|
  MonomirScalarize.forwarding_arms([{header: "dispatch(Action, Job): u64", body: body}], layout)
end
arms = summarize.call(dispatcher)
abort "wrong forwarding arm" unless arms == {["dispatch", "Action", "1", "Job", false] => "run_job"}
[dispatcher.sub("DIVERGE", "RETURN"), dispatcher.sub("RETURN = =var7", "RETURN = 3 u64"),
 dispatcher.sub("arg1, var8", "arg0, var8")].each do |other|
  abort "unsafe forwarding" unless summarize.call(other).empty?
end
edge = "\t\tASSIGN var0 = ENUM Action 1 { };\n\t\tASSIGN var1 = =var0;\n\t\tGOTO 7"
join = "\t\tASSIGN var2 = &arg0;\n\t\tASSIGN var3 = { var2, }: Job;\n\t\tCALL RETURN = dispatch(var1, var3, ) goto 4 else 6"
locals = [["var0", "Action"], ["var1", "Action"], ["var2", "&u64"], ["var3", "Job"]]
blocks = {"1" => edge, "2" => edge.sub("Action 1", "Action 0"), "7" => join}
before = blocks.dup
MonomirScalarize.forward_known_arms(blocks, locals, arms)
abort "missing user callback" unless blocks["1"].end_with?("CALL RETURN = run_job(var3, var4, ) goto 4 else 6")
abort "other incoming edges" unless blocks.except("1") == before.except("1")
puts "ok   user-defined enum dispatch"

bounds = lambda do |lines, ty = "usize"|
  blocks = {"0" => lines.map { |line| "\t\tASSIGN #{line};" }.join("\n")}
  MonomirScalarize.simplify_bounds(blocks, [["var0", ty], ["var1", "bool"]], [ty])
  blocks["0"].lines.last.strip
end
check = "var1 = BINOP var0 < 16 usize"
mask = "var0 = BINOP arg0 & 15 usize"
[mask, "var0 = BINOP arg0 % 16 usize", "var0 = BINOP arg0 >> 60 usize"].each do |expr|
  abort "missing range proof" unless bounds.call([expr, check]) == "ASSIGN var1 = true;"
end
["var0 = BINOP arg0 % 0 usize", "var0 = BINOP arg0 & 16 usize",
 "var0 = BINOP arg0 >> 64 usize", "var0 = =arg0", "(*var2) = =arg0"].each do |write|
  abort "unsafe range proof" unless bounds.call([mask, write, check]) == "ASSIGN #{check};"
end
abort "signed shift" if bounds.call(["var0 = BINOP arg0 >> 60 usize",
                                     "var1 = BINOP var0 < 16 i64"], "i64").include?("true")
abort "lost low bit" unless bounds.call([mask, "var0 = BINOP var0 & 14 usize"]).include?("& 14")
abort "redundant mask" unless bounds.call([mask, "var0 = BINOP var0 & 31 usize"]) == "ASSIGN var0 = =var0;"
puts "ok   unsigned bounds"

flags = "\t\tASSIGN var0 = ENUM Choice 0 { };\n\t\tSETFLAG df0 = 1;\n\t\tSETFLAG df1 = !df0;\n"
moves = "\t\tDROP var2;\n\t\tASSIGN var1 = =var0;\n"
blocks = {"0" => flags + "\t\tGOTO 1", "1" => moves + "\t\tSWITCH var1 { 2, 3 }"}
before = blocks.dup
locals = [["var0", "Choice"], ["var1", "Choice"]]
MonomirScalarize.thread_enum_moves(blocks, locals + [["var2", "Resource"]])
abort "threaded destructor" unless blocks == before
MonomirScalarize.thread_enum_moves(blocks, locals + [["var2", "&mut Resource"]])
abort "lost flags or reference drop" unless blocks["0"] == flags + moves + "\t\tGOTO 2"
puts "ok   drop flags on enum edges"

# A switch with one place to go is no branch; the block it goes to is joined to it unless another block goes there too.
one_way = lambda do |body|
  fn = { body: body }
  MonomirScalarize.one_way_switches([fn, { body: nil }])
  fn[:body]
end
first = "\t0: {\n\t\tASSIGN RETURN = =var0;\n\t\tSWITCH arg0 { 7, 7 }\n\t}\n"
other = ->(goes) { "\t6: {\n\t\t#{goes}\n\t}\n" }
last = "\t7: {\n\t\tDROP var1;\n\t\tRETURN\n\t}\n"
abort "one-way switch kept" unless one_way.call(first + other.call("DIVERGE") + last) ==
  "\t0: {\n\t\tASSIGN RETURN = =var0;\n\t\tDROP var1;\n\t\tRETURN\n\t}\n" + other.call("DIVERGE")
shared = other.call("CALL var2 = f(7 u64, ) goto 7 else 6") + last
abort "shared block joined" unless one_way.call(first + shared) == first.sub("SWITCH arg0 { 7, 7 }", "GOTO 7") + shared
loop_ = "\t0: {\n\t\tGOTO 1\n\t}\n\t1: {\n\t\tSWITCH var0 { 1, 1 }\n\t}\n"
abort "a loop on itself" unless one_way.call(loop_) == loop_.sub("SWITCH var0 { 1, 1 }", "GOTO 1")
branch = first.sub("7, 7", "7, 6") + other.call("DIVERGE") + last
abort "a branch was changed" unless one_way.call(branch) == branch
puts "ok   switches with one target"
