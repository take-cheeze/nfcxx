#!/usr/bin/env ruby
require_relative "../../scripts/monomir-alloc"
require_relative "../../scripts/monomir-drops"

body = <<~MIR.chomp.gsub(/^  /, "\t").gsub(/^/, "\t")
  let var0: *mut u32;
  let var1: usize;
  let var2: *mut [u32];
  0: {
    ASSIGN var0 = =(*arg0).0;
    ASSIGN var1 = =(*arg0).1;
    ASSIGN var2 = MAKEDST var0, var1;
    CALL RETURN = "drop_in_place"<[u32],>(var2, ) goto 1 else 2
  }
  1: {
    DROP arg0;
    RETURN
  }
  2: {
    DIVERGE
  }
MIR

expand = lambda do |code|
  plans = {"owner" => [["drop_items", 0], ["release", 8]]}
  fn = {header: "drop_items(&mut Owner): ()", body: code}
  MonomirAlloc.prune(plans, [fn])
  MonomirDrops.expand(plans, "owner")
end
abort "lost allocation cleanup" unless expand.call(body) == [["release", 8]]
[body.gsub("u32", "Item"), body.sub("goto 1", "goto 0"), body.sub("else 2", "else 1"),
 body.sub("DROP arg0;", "DROP (*arg0).0;"), body.sub("drop_in_place", "opaque"),
 body.sub("DROP arg0;", "ASSIGN (*arg0).1 = 0 usize;")].each do |other|
  abort "unsafe destructor pruning" unless expand.call(other) == [["drop_items", 0], ["release", 8]]
end
puts "ok   scalar element cleanup"
