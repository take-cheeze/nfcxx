#!/usr/bin/env ruby
# frozen_string_literal: true
# Contrastive probes for the x86-64 back end (docs/notes/probes.md), after the probe families of PAIR-V
# (arXiv:2612.23059): pairs of functionally equivalent instruction sequences, A and B, that differ in one controlled way,
# timed on this machine and, as a second opinion, modeled by llvm-mca. The answer is which form is faster here, as
# evidence for a scheduling / rematerialization / register-assignment decision of the QBE back end before it is coded.
#
#   ruby tools/probes/probe.rb [--only=f1,x1] [--iters=N] [--reps=N] [--cc=cc] [--mca-cpu=native] [--no-mca] [--keep=DIR] [--list]
#
# The variants are generated as asm (Intel syntax), so the instruction order and the registers are exactly what the probe
# says, whatever compiler is around. Each probe function runs its body in a loop; the live-out state of A and B must be
# bit-identical, and the families that only reorder (kind :reorder) must have the same instruction multiset in A and B.
# Both are checked before any time is reported, as a comparison of variants that differ in something else answers nothing.
require "open3"
require "optparse"
require "tmpdir"
require "fileutils"
require_relative "asmscan"

Probe = Struct.new(:name, :title, :kind, :live, :a, :b, :expect, keyword_init: true)

# --- the probe families -------------------------------------------------------------------------------------------------
# Registers: xmm0..xmm7 hold the state, loaded from the start of the buffer (rsi) by the prologue; rax is a scalar
# accumulator (0 at entry); rdi counts down; rdx is the output buffer; r8 is a scratch address register.
# Each loop iteration feeds its result back into its own input (a loop-carried chain), so that the out-of-order window
# cannot hide a longer dependence chain behind the next iteration's independent work.

def interleave(*chains)
  chains.map(&:dup).then { |cs| out = []; out << cs.map(&:shift) until cs.all?(&:empty?); out.flatten.compact }
end

PROBES = [
  # F1. Dependence depth: five XORs, a chain of depth 5 or a tree of depth 3, same result.
  Probe.new(
    name: "f1", kind: :rewrite, live: %w[xmm0],
    title: "dependence depth: a^b^c^d^e^f as a chain (A) or a tree (B), fed back into a",
    expect: "B faster (loop-carried depth 5 vs 3)",
    a: ["pxor xmm0, xmm1", "pxor xmm0, xmm2", "pxor xmm0, xmm3", "pxor xmm0, xmm4", "pxor xmm0, xmm5"],
    b: ["movdqa xmm6, xmm2", "pxor xmm6, xmm3", "movdqa xmm7, xmm4", "pxor xmm7, xmm5",
        "pxor xmm0, xmm1", "pxor xmm0, xmm6", "pxor xmm0, xmm7"]
  ),
  # F2. Cross-unit scheduling: two independent chains on different ports (pmuludq p01, pshufd p5), grouped or interleaved.
  Probe.new(
    name: "f2", kind: :reorder, live: %w[xmm0 xmm2],
    title: "cross-unit scheduling: a pmuludq chain and a pshufd chain, grouped (A) or interleaved (B)",
    expect: "no difference on an out-of-order core (the window sees both chains either way)",
    a: Array.new(4) { "pmuludq xmm0, xmm1" } + Array.new(4) { "pshufd xmm2, xmm2, 0x39" },
    b: interleave(Array.new(4) { "pmuludq xmm0, xmm1" }, Array.new(4) { "pshufd xmm2, xmm2, 0x39" })
  ),
  # F3. Unequal chains: a long chain L (6) and short chains S, T (2 each), all heads ready.
  Probe.new(
    name: "f3", kind: :reorder, live: %w[xmm0 xmm1 xmm2],
    title: "unequal chains: S1 T1 L1 S2 T2 L2..L6 (A) or L1 S1 T1 L2 S2 T2 L3..L6 (B)",
    expect: "no difference on an out-of-order core",
    a: ["pxor xmm1, xmm5", "pshufd xmm2, xmm2, 0x1b", "paddd xmm0, xmm4", "pxor xmm1, xmm5", "pshufd xmm2, xmm2, 0x1b",
        *Array.new(5) { "paddd xmm0, xmm4" }],
    b: ["paddd xmm0, xmm4", "pxor xmm1, xmm5", "pshufd xmm2, xmm2, 0x1b", "paddd xmm0, xmm4", "pxor xmm1, xmm5",
        "pshufd xmm2, xmm2, 0x1b", *Array.new(4) { "paddd xmm0, xmm4" }]
  ),
  # F4. Live range: a value used twice around an independent sequence W is kept (through a spill slot) or recomputed.
  Probe.new(
    name: "f4", kind: :rewrite, live: %w[xmm2 xmm3],
    title: "spill vs rematerialization: t=x^y used before and after W, reloaded from the stack (A) or recomputed (B)",
    expect: "depends on the core: a store-forwarded reload against one extra uop",
    a: ["movdqa xmm6, xmm0", "pxor xmm6, xmm1", "paddd xmm2, xmm6", "movdqu [rsp-24], xmm6",
        "pshufd xmm3, xmm3, 0x1b", "pshufd xmm3, xmm3, 0x39", "pshufd xmm3, xmm3, 0x1b", "pshufd xmm3, xmm3, 0x39",
        "movdqu xmm6, [rsp-24]", "paddd xmm2, xmm6"],
    b: ["movdqa xmm6, xmm0", "pxor xmm6, xmm1", "paddd xmm2, xmm6",
        "pshufd xmm3, xmm3, 0x1b", "pshufd xmm3, xmm3, 0x39", "pshufd xmm3, xmm3, 0x1b", "pshufd xmm3, xmm3, 0x39",
        "movdqa xmm7, xmm0", "pxor xmm7, xmm1", "paddd xmm2, xmm7"]
  ),
  # F5. A load placed right after its address (B) or after independent work C1, C2 (A); the loaded value feeds the next address.
  Probe.new(
    name: "f5", kind: :reorder, live: %w[xmm3 xmm4 xmm6 rax],
    title: "load placement: vector load after C1,C2 (A) or right after its address (B); the loop-carried address depends on it",
    expect: "no difference on an out-of-order core (the load issues when its address is ready)",
    a: ["lea r8, [rsi+rax]", "paddd xmm4, xmm5", "pshufd xmm6, xmm6, 0x1b", "movdqu xmm0, [r8]", "paddd xmm3, xmm0",
        "movd eax, xmm3", "and eax, 0xff0"],
    b: ["lea r8, [rsi+rax]", "movdqu xmm0, [r8]", "paddd xmm4, xmm5", "pshufd xmm6, xmm6, 0x1b", "paddd xmm3, xmm0",
        "movd eax, xmm3", "and eax, 0xff0"]
  ),
  # X1. False dependence on the destination: cvtsi2sd merges into its destination, which keeps a chain alive across iterations
  # unless a zeroing idiom breaks it. (The x86 relative of PAIR-V's WAR/WAW diagnosis: renaming removes true name
  # dependences in hardware, but not an instruction that reads its destination for the merge.)
  Probe.new(
    name: "x1", kind: :rewrite, live: %w[xmm3],
    title: "false dependence: cvtsi2sd into a register that still holds the last result (A) or after xorps zeroing (B)",
    expect: "B faster (A's iterations form a chain through the merge)",
    a: ["cvtsi2sd xmm0, edi", "movq xmm3, xmm0"],
    b: ["xorps xmm0, xmm0", "cvtsi2sd xmm0, edi", "movq xmm3, xmm0"]
  ),
].freeze

# --- generation ---------------------------------------------------------------------------------------------------------

def gp?(r) = r.match?(/\Ar[a-z0-9]+\z/)

def function(sym, body, live)
  s = +".globl #{sym}\n.type #{sym}, @function\n#{sym}:\n"
  8.times { |i| s << "  movdqu xmm#{i}, [rsi+#{16 * i}]\n" }
  s << "  xor eax, eax\n.L#{sym}_loop:\n"
  body.each { |l| s << "  #{l}\n" }
  s << "  dec rdi\n  jnz .L#{sym}_loop\n"
  live.each_with_index { |r, i| s << (gp?(r) ? "  mov [rdx+#{16 * i}], #{r}\n" : "  movdqu [rdx+#{16 * i}], #{r}\n") }
  s << "  ret\n.size #{sym}, .-#{sym}\n"
end

def generate(probes)
  asm = +".intel_syntax noprefix\n.text\n"
  tbl = +""
  probes.each do |p|
    asm << function("pa_#{p.name}", p.a, p.live) << function("pb_#{p.name}", p.b, p.live)
    tbl << "void pa_#{p.name}(long, const void *, void *); void pb_#{p.name}(long, const void *, void *);\n"
  end
  tbl << "static const struct probe P[] = {\n"
  probes.each { |p| tbl << "  {\"#{p.name}\", pa_#{p.name}, pb_#{p.name}, #{p.live.size}},\n" }
  tbl << "};\n"
  asm << ".section .note.GNU-stack,\"\",@progbits\n"
  [asm, tbl]
end

# The control a comparison needs before it says anything: a reorder-only probe must keep the instruction multiset.
def validate!(p)
  return unless p.kind == :reorder
  raise "probe #{p.name}: A and B differ in more than the order (kind :reorder)" unless p.a.sort == p.b.sort
end

# --- llvm-mca -----------------------------------------------------------------------------------------------------------

def mca_cycles(body, cpu)
  src = ".intel_syntax noprefix\n" + body.join("\n") + "\n"
  out, st = Open3.capture2e("llvm-mca", "-mtriple=x86_64-unknown-linux-gnu", "-mcpu=#{cpu}", "-iterations=300", stdin_data: src)
  return nil unless st.success?
  it = out[/^Iterations:\s+(\d+)/, 1]
  cy = out[/^Total Cycles:\s+(\d+)/, 1]
  it && cy ? cy.to_f / it.to_f : nil
end

# --- main ---------------------------------------------------------------------------------------------------------------

opt = { cxx: nil, cxxflags: "-O2", compile: false, verbose: false, iters: 4_000_000, reps: 9, cc: ENV["CC"] || "cc", mca_cpu: "native", mca: true, only: nil, keep: nil, list: false, tol: 3.0 }
OptionParser.new do |o|
  o.on("--only=LIST") { |v| opt[:only] = v.split(",") }
  o.on("--iters=N", Integer) { |v| opt[:iters] = v }
  o.on("--reps=N", Integer) { |v| opt[:reps] = v }
  o.on("--cc=CC") { |v| opt[:cc] = v }
  o.on("--mca-cpu=CPU") { |v| opt[:mca_cpu] = v }
  o.on("--no-mca") { opt[:mca] = false }
  o.on("--tolerance=PCT", Float) { |v| opt[:tol] = v }
  o.on("--keep=DIR") { |v| opt[:keep] = v }
  o.on("--list") { opt[:list] = true }
  o.on("--compile", "scan the asm that a compiler emits for FILES (.cpp, .c or .s) for the forms the probes found slow") { opt[:compile] = true }
  o.on("--cxx=CMD", "compiler command for --compile (default: ./nfcxx if built, else c++)") { |v| opt[:cxx] = v }
  o.on("--cxxflags=FLAGS") { |v| opt[:cxxflags] = v }
  o.on("-v", "--verbose") { opt[:verbose] = true }
end.parse!

# --- compiler mode ------------------------------------------------------------------------------------------------------
# Compile each file to asm and count the code forms that the probes measured as slower: a chain of >= 4 associative ops where
# a tree is shallower (f1), and a merging conversion or sqrt whose destination is not zeroed first (x1).
if opt[:compile]
  abort "probes: --compile needs files" if ARGV.empty?
  cxx = opt[:cxx] || (File.exist?(File.join(__dir__, "../../build/edg")) ? File.expand_path("../../nfcxx", __dir__) : "c++")
  tot = Hash.new(0)
  puts format("%-44s %6s %7s %5s %7s %8s %6s", "file", "chains", "merges", "open", "chained", "renamed", "zeroed")
  ARGV.each do |f|
    text = nil; dump = false
    if f.end_with?(".s", ".S")
      text = File.read(f)
    else
      # compile to an object and read the disassembly: every compiler has -c, and not every one has -S (nfcxx has not)
      Dir.mktmpdir("probes-cc") do |d|
        obj = f.end_with?(".o") ? f : File.join(d, "out.o")
        o, st = f.end_with?(".o") ? ["", Struct.new(:success?).new(true)] : Open3.capture2e("#{cxx} #{opt[:cxxflags]} -c -o #{obj} #{f}")
        if st.success? && File.exist?(obj)
          text, st2 = Open3.capture2e("objdump", "-d", "--no-show-raw-insn", obj)
          if st2.success? then dump = true else text = nil; puts format("%-44s objdump failed", f) end
        else
          puts format("%-44s compile failed: %s", f, o.lines.first.to_s.strip)
        end
      end
    end
    next unless text
    findings, = AsmScan.scan(text, objdump: dump)
    s = AsmScan.summarize(findings)
    puts format("%-44s %6d %7d %5d %7d %8d %6d", f, s[:chains], s[:merges], s[:open], s[:chained], s[:renamed], s[:zeroed])
    s.each { |k, v| tot[k] += v }
    if opt[:verbose]
      findings.reject { |x| x.kind == :merge && x.detail =~ /\A(zeroed|renamed)/ }.each do |x|
        puts "    #{x.func}:#{x.line}: #{x.text}\n        #{x.detail}"
      end
    end
  end
  puts format("%-44s %6d %7d %5d %7d %8d %6d", "total", tot[:chains], tot[:merges], tot[:open], tot[:chained], tot[:renamed], tot[:zeroed])
  puts "(a chain is f1's loser and open/chained merges are x1's, when on a critical path; zeroed/renamed merges are fine; compiler: #{cxx} #{opt[:cxxflags]})"
  exit 0
end

if opt[:list]
  PROBES.each { |p| puts "#{p.name}  #{p.title}\n    expected: #{p.expect}" }
  exit 0
end
unless RbConfig::CONFIG["host_cpu"] =~ /x86_64|amd64/ && RbConfig::CONFIG["host_os"] =~ /linux/
  puts "probes: skipped (x86-64 Linux only)"
  exit 0
end

probes = PROBES.select { |p| opt[:only].nil? || opt[:only].include?(p.name) }
abort "probes: no such probe: #{opt[:only].inspect}" if probes.empty?
probes.each { |p| validate!(p) }

dir = opt[:keep] || Dir.mktmpdir("probes")
FileUtils.mkdir_p(dir)
begin
  asm, tbl = generate(probes)
  File.write(File.join(dir, "probes.s"), asm)
  File.write(File.join(dir, "table.h"), tbl)
  here = __dir__
  exe = File.join(dir, "probe_main")
  out, st = Open3.capture2e(opt[:cc], "-O2", "-I#{dir}", File.join(here, "main.c"), File.join(dir, "probes.s"), "-o", exe)
  abort "probes: build failed\n#{out}" unless st.success?
  out, st = Open3.capture2e(exe, opt[:iters].to_s, opt[:reps].to_s, *probes.map(&:name))
  rows = out.lines.map(&:split)
  mca_on = opt[:mca] && system("llvm-mca --version", out: File::NULL, err: File::NULL)

  cpu = File.read("/proc/cpuinfo")[/model name\s*:\s*(.*)/, 1] rescue nil
  puts "machine: #{cpu}  (#{opt[:iters]} iterations x #{opt[:reps]} reps, minimum; tsc ticks per iteration)"
  puts format("%-3s %8s %8s %8s  %-26s  %s", "", "A", "B", "B/A", "measured", mca_on ? "llvm-mca A B (#{opt[:mca_cpu]})" : "")
  bad = false
  probes.each do |p|
    name, ta, tb, ok = rows.find { |r| r[0] == p.name }
    if name.nil? || ok != "ok"
      puts format("%-3s  live-out state of A and B differs: the comparison is void", p.name)
      bad = true
      next
    end
    ta = ta.to_f; tb = tb.to_f
    d = (tb - ta) / ta * 100
    verdict = d.abs < opt[:tol] ? "no difference (<#{opt[:tol]}%)" : (d < 0 ? "B faster by #{(-d).round(1)}%" : "A faster by #{d.round(1)}%")
    m = mca_on ? [mca_cycles(p.a, opt[:mca_cpu]), mca_cycles(p.b, opt[:mca_cpu])] : nil
    mtxt = m && m.all? ? format("%.2f %.2f", *m) : ""
    puts format("%-3s %8.3f %8.3f %8.3f  %-26s  %s", p.name, ta, tb, tb / ta, verdict, mtxt)
    puts "    #{p.title}"
  end
  puts "(expected results: `--list`; the unit is tsc ticks, so only the ratio B/A is comparable)"
  exit(bad ? 1 : 0)
ensure
  FileUtils.rm_rf(dir) unless opt[:keep]
end
