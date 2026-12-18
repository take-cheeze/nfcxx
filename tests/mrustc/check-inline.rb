#!/usr/bin/env ruby
require_relative "../../scripts/monomir-scalarize"
require_relative "../../scripts/monomir-inline"

# Two independent numbering spaces, a projected argument and an
# unrelated caller local with the same number as the callee's local.
def mir(text)
  text.chomp.gsub(/^  /, "\t").gsub(/^/, "\t")
end

caller = mir(<<~MIR)
  let var0: Choice;
  let var1: NoDrop;
  0: {
    CALL var0 = private_job(arg0.0, ) goto 1 else 2
  }
  1: {
    DROP var1;
    SWITCH var0 { 3, 4 }
  }
  2: {
    DIVERGE
  }
  3: {
    ASSIGN RETURN = 0 u64;
    RETURN
  }
  4: {
    ASSIGN RETURN = =var0@1 .0;
    RETURN
  }
MIR
job = mir(<<~MIR)
  let var0: bool;
  0: {
    ASSIGN var0 = BINOP arg0 == 0 u64;
    IF var0 goto 1 else 2
  }
  1: {
    ASSIGN RETURN = ENUM Choice 0 { };
    RETURN
  }
  2: {
    ASSIGN RETURN = ENUM Choice 1 { arg0, };
    RETURN
  }
MIR
fuse = lambda do |body, work, drop = nil, private_job = true|
  f = {body: body}
  g = {header: "private_job(u64): Choice", body: work, specialized: private_job}
  MonomirInline.fuse([f, g], {"NoDrop" => {drop: drop}})
  f[:body]
end
out = fuse.call(caller, job)
abort "missed private call" if out.include?("CALL private_job") || out.include?("= private_job(")
abort "argument not captured" unless out.include?("ASSIGN var2 = =arg0.0;")
abort "incorrect branch labels" unless out.include?("IF var3 goto 6 else 7")
[3, 4].each do |arm|
  abort "incorrect edge" unless out.include?("ASSIGN var0 = =var4;\n\t\tDROP var1;\n\t\tGOTO #{arm}")
end
abort "observable drop" unless fuse.call(caller, job, "drop_glue") == caller
abort "public call" unless fuse.call(caller, job, nil, false) == caller
[job.sub("goto 1", "goto 99"), job.sub("ENUM Choice 0 { }", "=var0"),
 job.sub("IF var0", "SETFLAG df0 = 1;\n\t\tIF var0")].each do |bad|
  abort "unsafe inline" unless fuse.call(caller, bad) == caller
end
puts "ok   private two-arm dispatch"
