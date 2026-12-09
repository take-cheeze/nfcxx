#!/usr/bin/env ruby
# frozen_string_literal: true
# uopgen's translation validator (scripts/uopgen/validate.rb, docs/notes/uop-validate.md): the programs of every option set pass,
# and programs with the bugs polyhedral optimizers are known for fail, each for its own reason.
require "open3"
require "stringio"
require "tmpdir"
require_relative "../../../scripts/uopgen/fuzz"

V = UopGen::Validate
$checks = 0

def check(cond, msg = "assertion failed")
  $checks += 1
  abort "FAIL: #{msg}" unless cond
end

def load(g) = UopGen::Graph.load(StringIO.new(g.to_json))

# [5, 8] @ [8, 40] + 3: 5 rows (not a multiple of the tiles 2, 3, 4), 40 columns (one vector and a scalar tail of 8)
def matmul_graph
  g = UopGen::Fuzz::G.new(Random.new(1))
  c = g.matmul(g.var([5, 8]), g.var([8, 40]))
  g.roots << g.alu("ADD", c, g.const(3, [5, 40]))
  load(g)
end

mm = matmul_graph

# 1. every option set gives a program equivalent to the scalar one, with as many instances as output elements
UopGen::Fuzz::OPTION_SETS.each do |o|
  r = V.check(mm, target: "hexagon", opts: o)
  check(r.ok, "#{o}: #{r}")
  check(r.stats[:instances] == 5 * 40 * 2, "#{o}: #{r.stats[:instances]} instances")
end
check(V.check(mm, target: "host", opts: {}).ok, "host")
check(V.check(mm, target: "hexagon", opts: { dma: true }).stats[:copies] == 10, "one copy per row of each of the two kernels with --overlap=dma")

# 2. bugs, injected into the emitted C, each caught with its reason
base = { tile: 2, dma: true }
src = V.render(mm, "hexagon", base)
bugs = {
  # the double buffer: the wrong half, or no wait before reading the copy
  "wrong half" => [->(s) { s.sub("(i0 & 1) * 32", "((i0 + 1) & 1) * 32") }, /while a copy into it is under way/],
  "no wait" => [->(s) { s.sub("nfc_dma_wait();", ";") }, /while a copy into it is under way/],
  # tiling: the rows left over skipped (Pluto's code generation skipping iterations), a tile row reading another row's operand
  "tail skipped" => [->(s) { s.sub("for (; i0 < 5; i0++) {", "for (; i0 < 4; i0++) {") }, /never written/],
  "tile row" => [->(s) { s.sub("nfc_vsplat(in_0[((i0 + 1)) * 8 + r1])", "nfc_vsplat(in_0[(i0) * 8 + r1])") }, /computed from the wrong values/],
  # the reduction one short, and the vector loop running past the end (extra iterations)
  "short reduction" => [->(s) { s.sub("r1 < 8; r1++) {\n          vacc0", "r1 < 7; r1++) {\n          vacc0") }, /missing in_0\[7\]/],
  "vector overrun" => [->(s) { s.sub("j + 32 <= 40; j += 32) {\n        nfc_vi32 vacc0", "j < 40; j += 32) {\n        nfc_vi32 vacc0") }, /outside its/],
  # a kernel moved before the one it reads (a reversed dependence)
  "kernels swapped" => [lambda do |s|
    a = s.index("  { /* REDUCE_SUM")
    b = s.index("  { /* ADD")
    e = s.index("done:")
    s[0...a] + s[b...e] + s[a...b] + s[e..]
  end, /copy of nfc_arena\+0, never written|never written/],
}
bugs.each do |name, (f, why)|
  m = f[src]
  check(m != src, "#{name}: the mutation did not apply")
  r = V.check(mm, target: "hexagon", opts: base, source: m)
  check(!r.ok, "#{name}: not caught")
  check(r.errors.any? { |e| e.match?(why) }, "#{name}: caught for another reason: #{r.errors.first}")
end

# 2b. --vtcm chunks (B staged along k in chunks, each chunk adding to what the one before stored): the partial sums are one
# instance, and a chunk that restarts the sum, runs a tail again, or reads the wrong chunk buffer is caught
chunked = { vtcm: 0, vtcm_chunk: 128 }
csrc = V.render(mm, "hexagon", chunked)
check(csrc.include?("[vtcm chunks 4]"), "the matmul is staged in chunks")
check(V.check(mm, target: "hexagon", opts: chunked, source: csrc).ok, "chunked")
{
  "chunk restarts the sum" => [->(s) { s.sub("nfc_k0 ? nfc_vld(&tmp0[(i0) * 40 + j]) : nfc_vsplat(0)", "nfc_vsplat(0)") }, /written 2 times/],
  "tail in every chunk" => [->(s) { s.sub("j < 40 && nfc_k0 == 0; j++", "j < 40; j++") }, /written 2 times/],
  "chunk wrong half" => [->(s) { s.sub("+ ((nfc_k0 / nfc_kc) & 1) * 640", "+ (((nfc_k0 / nfc_kc) + 1) & 1) * 640") }, /under way|wrong values/],
  "chunk no wait" => [->(s) { s.sub("if (nfc_chk) {\n        nfc_dma_wait();", "if (nfc_chk) {\n        ;") }, /under way/],
}.each do |name, (f, why)|
  m = f[csrc]
  check(m != csrc, "#{name}: the mutation did not apply")
  r = V.check(mm, target: "hexagon", opts: chunked, source: m)
  check(!r.ok, "#{name}: not caught")
  check(r.errors.any? { |e| e.match?(why) }, "#{name}: caught for another reason: #{r.errors.first}")
end

# 3. the arena: two intermediates placed at the same bytes while both live (a broken liveness plan) is a clobbered read
chain = load(UopGen::Fuzz.graph(8))   # two intermediates, at arena + 0 and + 112
good = V.render(chain, "hexagon", {})
check(V.check(chain, target: "hexagon", source: good).ok, "chain")
check(good.scan(/\(arena \+ (\d+)\)/).flatten.uniq.size == 2, "seed 8 has two intermediates in the arena")
bad = good.gsub(/\(arena \+ \d+\)/, "(arena + 0)")
r = V.check(chain, target: "hexagon", source: bad)
check(!r.ok && r.errors.any? { |e| e.include?("computed from the wrong values") }, "arena overlap not caught: #{r}")

# 4. Pluto's tiling bug (arXiv 2612.08368, Program 3), here as a write the tiled loops must not move before a read: a kernel that
# reads the output of the one before it, rendered with every option set, from the auditor's graphs
(1..6).each do |seed|
  g = load(UopGen::Fuzz.graph(seed))
  UopGen::Fuzz::OPTION_SETS.each do |o|
    r = V.check(g, target: "hexagon", opts: o)
    check(r.ok, "fuzz seed #{seed} #{o}: #{r}")
  end
end

# 5. the instance traces, and the Lean checker on them when it is built (lean/: lake build nfcxx_ir)
rep = V.check(mm, target: "hexagon", opts: { tile: 3, dma: true })
tr = V.trace(rep)
check(tr.start_with?("source 400\n") && tr.include?("\ntarget 400\n"), "trace header")
lean = File.expand_path("../../../lean/.lake/build/bin/nfcxx_ir", __dir__)
if File.executable?(lean)
  Dir.mktmpdir do |d|
    File.write(File.join(d, "ok.txt"), tr)
    out, st = Open3.capture2e(lean, "poly", File.join(d, "ok.txt"))
    check(st.success? && out.include?("valid: 400"), "lean poly: #{out}")
    # the target's first instance moved to the end: whatever read it now runs before it
    lines = tr.lines
    t = lines.index("target 400\n")
    moved = lines[0..t] + lines[t + 2..] + [lines[t + 1]]
    File.write(File.join(d, "bad.txt"), moved.join)
    out, st = Open3.capture2e(lean, "poly", File.join(d, "bad.txt"))
    check(!st.success? && out.include?("conflicts with"), "lean poly accepted a reversed dependence: #{out}")
  end
else
  puts "  (lean/.lake/build/bin/nfcxx_ir not built: the Lean checker is skipped)"
end

# 6. uopgen.rb --validate: exit 0 and the program, or 1 with the reasons
Dir.mktmpdir do |d|
  path = File.join(d, "mm.json")
  g = UopGen::Fuzz::G.new(Random.new(1))
  c = g.matmul(g.var([5, 8]), g.var([8, 40]))
  g.roots << c
  File.write(path, g.to_json)
  script = File.expand_path("../../../scripts/uopgen/uopgen.rb", __dir__)
  out, st = Open3.capture2e("ruby", script, "--target=hexagon", "--tile=3", "--overlap=dma", "--validate", "--c", path)
  check(st.success? && out.include?("int nfcuop_run("), "uopgen --validate: #{out[0, 300]}")
end

puts "tests/uop/validate/test_validate.rb: #{$checks} checks passed"
