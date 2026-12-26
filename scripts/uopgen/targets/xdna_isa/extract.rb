#!/usr/bin/env ruby
# frozen_string_literal: true

# Makes aie2p.json, the tables of the AIE2P core that xdna_isa.rb reads, from the TableGen files of AMD's open compiler
# (Xilinx/llvm-aie, Apache-2.0 WITH LLVM-exception): instructions with their slot and operands, the timing of each
# (itineraries), the registers and what they overlap, and the formats that put slots into one instruction word.
#
#   llvm-tblgen --dump-json -I llvm/include -I llvm/lib/Target/AIE -I llvm/lib/Target/AIE/aie2p \
#       llvm/lib/Target/AIE/aie2p/AIE2P.td -o dump.json
#   ruby extract.rb dump.json llvm/lib/Target/AIE/aie2p/AIE2PGenSchedule.td COMMIT > aie2p.json
#
# Any llvm-tblgen of LLVM 21 or later will do; it only has to read the files.
require "json"

dump, sched, commit = ARGV
abort "usage: extract.rb dump.json AIE2PGenSchedule.td COMMIT" unless commit
J = JSON.parse(File.read(dump))
inst_of = J["!instanceof"]
ref = ->(x) { x && x["def"] }

# Registers: the name as the disassembler prints it, and the units (registers without parts) it covers.
regs = inst_of["Register"].select { |n| J[n]["Namespace"] == "AIE2P" }
leaves = Hash.new do |h, n|
  subs = J[n]["SubRegs"].map(&ref)
  h[n] = subs.empty? ? [n] : subs.flat_map { |s| h[s] }.uniq
end
unit_of = {}
regs.each { |n| leaves[n].each { |u| unit_of[u] ||= unit_of.size } }
reg_tab = regs.to_h { |n| [n.downcase, leaves[n].map { |u| unit_of[u] }.sort] }
# the few that print under another name (d0_3d prints as d0, l0 as r1:r0)
printed = regs.reject { |n| J[n]["AsmName"].downcase == n.downcase }.to_h { |n| [n.downcase, J[n]["AsmName"].downcase] }
aliased = regs.reject { |n| J[n]["Aliases"].empty? }
abort "aliases are not handled: #{aliased.first(5)}" unless aliased.empty?
asm = ->(n) { n.downcase }

members = Hash.new do |h, c|
  dag = J[c]["MemberList"]
  op = ref.(dag["operator"])
  abort "class #{c}: operator #{op}" unless op == "add"
  h[c] = dag["args"].flat_map { |a, _| (d = ref.(a)) && J[d]["!superclasses"].include?("RegisterClass") ? h[d] : [asm.(d)] }.uniq
end
classes = {}
operand = lambda do |d|
  sup = J[d]["!superclasses"]
  c = sup.include?("RegisterOperand") ? ref.(J[d]["RegClass"]) : (d if sup.include?("RegisterClass"))
  next nil unless c # an immediate
  classes[c] ||= members[c]
  c
end

# Itineraries, as cycles relative to the cycle of issue (TableGen counts from 1; here the issue cycle is 0).
names = {}
File.foreach(sched) do |l|
  next unless l =~ /\A(?:Mem)?InstrItinData<(\w+),/
  names[$1] = l.scan(%r{/\*(\w+)\*/\s*-?\d}).flatten
end
stage = lambda do |s|
  r = J[s]
  [r["Units"].map(&ref), r["Cycles"], r["TimeInc"], r["Kind"]]
end
itin_data = {}
inst_of["InstrItinData"].each do |n|
  r = J[n]
  t = 0
  uses = []
  r["Stages"].each do |s|
    units, cyc, inc, kind = stage.(ref.(s))
    units.each { |u| uses << [u, t, cyc, kind] if cyc.positive? && u != "EMPTY_FU" }
    t += inc.negative? ? cyc : inc
  end
  d = { "cyc" => r["OperandCycles"].map { |c| c - 1 }, "res" => uses }
  byp = r["Bypasses"].map(&ref)
  d["byp"] = byp unless byp.all? { |x| x == "NoBypass" }
  d["mem"] = [r["FirstMemCycle"] - 1, r["LastMemCycle"] - 1] if r["FirstMemCycle"]
  cls = ref.(r["TheClass"])
  abort "itinerary #{cls} twice" if itin_data[cls]
  abort "itinerary #{cls}: #{names[cls]&.size} names, #{d['cyc'].size} cycles" unless names[cls]&.size == d["cyc"].size
  itin_data[cls] = d
end

itins = [] # the distinct ones
itin_ix = {}
bad = []
use_itin = lambda do |cls, ops, inst|
  d = itin_data[cls] or next nil
  # the cycles are of the operands in the order outs, ins, implicit defs, implicit uses: check it by the names
  want = names[cls].map(&:downcase)
  bad << "#{inst} #{cls}: #{want} against #{ops}" unless want == ops
  itin_ix[d] ||= (itins << d).size - 1
end

insts = []
inst_of["Instruction"].each do |n|
  r = J[n]
  next unless r["Namespace"] == "AIE2P" && r["Slot"] && r["isPseudo"].zero? && r["isCodeGenOnly"].zero?
  ops = %w[OutOperandList InOperandList].map { |k| r[k]["args"].map { |d, nm| [nm, operand.(ref.(d))] } }
  imp = %w[Defs Uses].map { |k| r[k].map { |d| asm.(ref.(d)) } }
  opn = (ops[0] + ops[1]).map { |nm, _| nm.downcase } + imp[0] + imp[1]
  alts = r["ItineraryRegPairs"].map do |p|
    pr = J[ref.(p)]
    cond = pr["RegTypeList"].map do |q|
      qr = J[ref.(q)]
      c = ref.(qr["RegClass"])
      classes[c] ||= members[c]
      [qr["OperandIdx"], c]
    end
    [cond, use_itin.(ref.(pr["Itinerary"]), opn, n)]
  end
  i = { "n" => n, "asm" => r["AsmString"], "slot" => J[ref.(r["Slot"])]["FieldToFind"], "outs" => ops[0], "ins" => ops[1],
        "itin" => use_itin.(ref.(r["Itinerary"]), opn, n) }
  i["defs"] = imp[0] unless imp[0].empty?
  i["uses"] = imp[1] unless imp[1].empty?
  i["alts"] = alts unless alts.empty?
  i["tied"] = r["Constraints"] unless r["Constraints"].empty?
  flags = { "hasDelaySlot" => "delay", "mayLoad" => "load", "mayStore" => "store", "isBranch" => "branch", "isCall" => "call",
            "isReturn" => "ret", "isSlotNOP" => "nop", "isBarrier" => "barrier", "isIndirectBranch" => "indirect" }
  f = flags.select { |k, _| r[k] == 1 }.values
  i["f"] = f unless f.empty?
  insts << i
end
abort "operand names differ from the itinerary's:\n#{bad.first(10).join("\n")}\n(#{bad.size})" unless bad.empty?

formats = inst_of["AIE2PCompositeInst"].map do |n|
  r = J[n]
  [n, r["Size"], r["InOperandList"]["args"].map { |d, _| J[ref.(d)]["FieldToFind"] }]
end

out = { "from" => "Xilinx/llvm-aie #{commit}, Apache-2.0 WITH LLVM-exception; made by scripts/uopgen/targets/xdna_isa/extract.rb",
        "regs" => reg_tab, "printed" => printed, "classes" => classes, "formats" => formats, "itins" => itins, "insts" => insts }
puts "{"
puts out.map { |k, v|
  body = case k
         when "from" then JSON.generate(v)
         when "regs", "classes", "printed" then "{\n" + v.map { |a, b| "#{JSON.generate(a)}:#{JSON.generate(b)}" }.join(",\n") + "\n}"
         else "[\n" + v.map { |e| JSON.generate(e) }.join(",\n") + "\n]"
         end
  "#{JSON.generate(k)}:#{body}"
}.join(",\n")
puts "}"
