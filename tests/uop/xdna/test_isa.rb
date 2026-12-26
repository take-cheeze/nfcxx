#!/usr/bin/env ruby
# frozen_string_literal: true

# The timing model of the AIE2P core (scripts/uopgen/targets/xdna_isa.rb): the tables, the reading of operations, the
# gaps and unit clashes, and a core program that AMD's compiler scheduled, which must pass whole and fail when changed.
require_relative "../../../scripts/uopgen/targets/xdna_isa"

I = XdnaIsa
$passed = 0
def check(cond, msg)
  raise "FAIL: #{msg}" unless cond

  $passed += 1
end

def raises(msg)
  yield
  check(false, msg)
rescue ArgumentError
  check(true, msg)
end

# 1. Tables
check(I::T["insts"].size >= 850 && I::REGS.size >= 350 && I::FORMATS.size == 77, "table sizes")
check(I::T["insts"].all? { |i| i["itin"] || i["n"] == "NOP" }, "every instruction has its timing")
slots = %w[lda ldb alu mv st vec lng]
(1..slots.size).each do |n|
  slots.combination(n) do |c|
    want = !(c.include?("lng") && (c.include?("alu") || c.include?("mv")))
    check(!I.format(c).nil? == want, "format for #{c.join('+')}")
  end
end
check(I.format(%w[vec vec]).nil?, "a slot twice")
check(I.format(%w[alu])[1] == 4 && I.format(%w[lng])[1] == 6 && I.format(%w[nop])[1] == 2, "sizes of single slots")
check(I.format(%w[lda ldb st alu mv vec])[1] == 16, "the widest word")
check(I.overlap?("x4", "wl4") && I.overlap?("dm0", "bmll0") && !I.overlap?("wl4", "wh4") && !I.overlap?("r3", "r4"), "register parts")

# 2. Operations from text
mac = I.op("vmac.f dm0, dm0, x2, x0, r3")
check(mac.slot == "vec" && mac.ops[0].def && mac.ops[0].cyc == 5 && mac.ops[1].cyc == 3 && !mac.ops[1].def, "vmac.f")
load = I.op("vlda\t bmll0, [p0], #0x40")
check(load.slot == "lda" && load.mem == [4, 4] && load.flag?("load") && load.ops.map(&:reg) == ["bmll0", "p0", "p0", nil], "vlda")
check(load.ops[0].cyc == 6 && load.ops[1].def && load.ops[1].cyc.zero? && load.imm == { "imm" => 0x40 }, "vlda's operands")
check(I.op("jnz r17, #0x19e0").flag?("delay") && I.op("ret lr").flag?("delay") && I.op("nopv").nop?, "flags")
lda_r = I.op("lda r13, [sp, #-92]")
lda_p = I.op("lda p6, [sp, #-64]")
check(lda_r.name == lda_p.name && lda_r.res.any? { |u, *| u == "R_WA_PORT" } && lda_p.res.none? { |u, *| u == "R_WA_PORT" },
      "timing chosen by the operand's register")
check(I.op("acq #0x33, r14").lock? && !mac.lock?, "locks")
raises("an unknown mnemonic") { I.op("frobnicate r1") }
raises("a register of the wrong class") { I.op("vmac.f dm0, dm0, r2, x0, r3") }
raises("missing operands") { I.op("add r7, r1") }

# 3. Gaps: b after a in the program
conv = I.op("vconv.bf16.fp32 wl2, bmll0")
check(I.gap(load, conv) == 7, "a loaded vector is there 7 cycles later")
check(I.gap(mac, mac) == 3, "an accumulation every 3 cycles")
check(I.gap(conv, I.op("vmac.f dm1, dm1, x2, x0, r3")) == 2, "conversion, then its use")
add = I.op("add r7, r1, r5")
shl = I.op("lshl r7, r7, r4")
check(I.gap(add, shl) == 1 && I.gap(shl, add) == 1, "scalars: the next cycle")
check(I.gap(I.op("mov r17, r18"), I.op("mova r18, #0x1")).zero?, "an overwrite may share the reader's word")
check(I.gap(add, I.op("add r8, r1, r5")) == 1, "two adds both write the carry")
check(I.gap(I.op("mov r1, r2"), I.op("mov r3, r4")).nil?, "no common register, no gap")
store = I.op("vst x0, [p1, dj0]")
check(I.gap(I.op("vbcst.32 x0, r4"), store) <= 2, "a store reads its data late")
check(I.gap(store, load) == 1 && I.gap(load, store) == 1, "memory order")
check(I.gap(load, I.op("vlda bmll1, [p2], #0x40")).nil? && I.gap(load, load) == 1, "two loads meet only in a pointer")
rel = I.op("rel #0x32, r15")
check(I.gap(rel, load) == 4 && I.gap(load, rel) == 4, "locks and memory")

# 4. Units
acq = I.op("acq #0x33, r14")
check(I.clash(acq, rel, 3) == "LCKREQ" && I.clash(acq, rel, 4).nil?, "two locks 4 cycles apart")
check(I.clash(add, shl, 0).nil?, "no unit in common")

# 5. A core program as the compiler scheduled it
text = File.read(File.join(__dir__, "isa_core.dis"))
words = I::Program.read(text)
prog = I::Program.new(words).check
check(prog.issues.empty?, "the compiler's schedule passes: #{prog.issues.first(3)}")
st = prog.stats
check(st[:words] == words.size && st[:words] > 2400 && st[:ops] > 2500 && st[:loops] == 17, "its size #{st}")
check(st[:calls] > 50 && st[:unaligned_returns] == 1, "return addresses on 16 bytes")
check(st[:one_cycle_from_a_clash] > 500, "units are used a cycle apart")
tight = prog.slack.select { |(_, k), h| k == :reads_after_write && h[0].positive? }.keys.map(&:first)
writers = prog.slack.keys.map(&:first).uniq
check(writers.size >= 55 && tight.size >= writers.size - 2, "results are read in the first cycle they are there (#{tight.size} of #{writers.size})")
raises("zero words left out") { I::Program.read("       0:      \tnop\t\n\t\t...\n       8:      \tnop\t\n") }

# 6. Changes that must not pass
copy = -> { words.map { |w| w.dup.tap { |x| x.ops = x.ops.dup } } }
find = ->(ws, &blk) { ws.index(&blk) or raise "nothing to change" }
issues = ->(ws) { I::Program.new(ws).check.issues }

ws = copy.()
i = find.(ws) { |w| w.ops.any? { |o| o.slot == "vec" && !o.nop? } }
ws[i].ops << I.op("vbcst.32 x0, r4")
check(issues.(ws).any? { |s| s.include?("no format") }, "two operations in the vec slot")

ws = copy.()
i = find.(ws) { |w| w.ops.size == 1 && w.ops[0].slot == "alu" && w.size == 4 }
ws[i].size = 6
check(issues.(ws).any? { |s| s.include?("alu in 6 bytes") }, "a word of the wrong size")

ws = copy.()
i = find.(ws) { |w| w.ops.any? { |o| o.mnemonic == "jnz" } }
ws[i + 2].ops << I.op("ret lr") unless ws[i + 2].ops.any? { |o| o.slot == "alu" || o.slot == "lng" }
ws[i + 2].ops = [I.op("ret lr")] if ws[i + 2].ops.none? { |o| o.mnemonic == "ret" }
check(issues.(ws).any? { |s| s.include?("in a delay slot") }, "a return in a delay slot")

ws = copy.()
i = find.(ws) { |w| w.ops.any? { |o| o.mnemonic == "jz" && o.imm["i"] } }
j = ws[i].ops.index { |o| o.mnemonic == "jz" }
ws[i].ops[j] = I.op("jz r0, #0x#{(ws[i].ops[j].imm['i'] + 2).to_s(16)}")
check(issues.(ws).any? { |s| s.include?("target") }, "a jump to no word")

ws = copy.()
i = find.(ws) { |w| w.ops.any? { |o| o.mnemonic == "acq" } }
ws[i + 1].ops = [I.op("rel #0x32, r15")]
check(issues.(ws).any? { |s| s.include?("LCKREQ") }, "a lock right after a lock")

# a word that only pads can be taken out: the units and the loop rules must notice a good part of these (a sample)
pads = words.each_index.select { |k| words[k].ops.all?(&:nop?) && words[k].label.nil? && k.positive? }
pads = pads.each_slice(pads.size / 40).map(&:first)
caught = pads.count do |k|
  ws = words.reject.with_index { |_, n| n == k }
  !I::Program.new(ws).check.issues.empty?
end
check(pads.size >= 40 && caught * 5 >= pads.size, "taking a padding word out is noticed (#{caught} of #{pads.size})")

puts "taking a padding word out is noticed in #{caught} of #{pads.size}"
puts "#{$PROGRAM_NAME}: #{$passed} checks passed"
