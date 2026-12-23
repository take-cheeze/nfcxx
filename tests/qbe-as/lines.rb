#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Tries many random statements, right and wrong, against GNU as: qbe-as must take exactly those that it takes without an error or
# a warning (--subset: only some of them), and all of them together must give the same code.
# Usage: tests/qbe-as/lines.rb KIND AS QBE-AS LINES SEED COUNT [--subset]     (LINES: lines.cpp, built)
#   KIND: avx512, avx512-i386, system, system-i386 (in/out, segment and control registers, stack), code16 (these and others in 16-bit code), atomics and sve (arm64), or macos-x86_64:FILE and macos-arm64:FILE for the lines of FILE against clang
require "tmpdir"
subset = !ARGV.delete("--subset").nil?
kind, as, qbe_as, tool, seed, count = ARGV
abort "usage: lines.rb KIND AS QBE-AS LINES SEED COUNT" unless count
srand(seed.to_i)
arch = { "avx512" => "x86_64", "avx512-i386" => "i386", "code16" => "i386", "system" => "x86_64", "system-i386" => "i386", "atomics" => "arm64", "sve" => "arm64" }.fetch(kind.sub(/:.*/m, "")) { |k| k }
macos = arch.start_with?("macos-")
prefix = { "code16" => "\t.code16gcc\n", "atomics" => "\t.arch armv8.1-a\n", "sve" => "\t.arch armv8-a+sve\n" }.fetch(kind, "")
opts = { "x86_64" => ["--64"], "i386" => ["--32"], "arm64" => [] }.fetch(arch) { ["-target", "#{arch == "macos-arm64" ? "arm64" : "x86_64"}-apple-macos11", "-ferror-limit=0", "-c"] }

def avx512(names, i386)
  register = ->(c) { "%#{c}mm#{i386 ? rand(8) : [rand(8), rand(8..15), rand(16..31)].sample}" }
  k = -> { "%k#{rand(8)}" }
  memory = lambda do
    b = i386 ? %w[(%eax) (%ebp) (%esp) (%eax,%ecx,4) (,%ebx,8)].sample : %w[(%rax) (%rbp) (%r13) (%rsp) (%rax,%rcx,4) (%r9,%r10) (,%rbx,8) x(%rip) %fs:8(%rax)].sample
    d = ["", "", 64, -64, 128, 16, 8, 4, 2, 32, 1, -1024, 4096, -8192, 8128, 1016, 508, 0x12345, 127, "x"].sample
    b.start_with?("(") ? "#{d}#{b}" : b
  end
  general = -> { (i386 ? %w[%eax %ecx %edi] : %w[%eax %ecx %r9d %rax %r10 %rdi]).sample }
  any = -> { register.(%w[x y z].sample) }
  m = names.sample
  l = %w[x y z].sample
  a = case rand(10)
      when 0..3 then register.(l)
      when 4 then any.()
      when 5, 6 then memory.()
      when 7 then "#{memory.()}{1to#{[2, 4, 8, 16].sample}}"
      when 8 then general.()
      else k.()
      end
  v = [register.(l)] * 7 + [any.(), k.()]
  d = case rand(12)
      when 0..5 then register.(l)
      when 6 then any.()
      when 7, 8 then k.()
      when 9, 10 then memory.()
      else general.()
      end
  d += ["", "", "{%k#{rand(1..7)}}", "{%k1}{z}"].sample if rand < 0.7
  ops = rand < 0.7 ? [a, v.sample, d] : [a, d]
  ops.unshift(%w[{rn-sae} {rd-sae} {ru-sae} {rz-sae} {sae}].sample) if rand < 0.12
  ops.unshift("$#{[0, 1, 3, 0x55, 255, 17].sample}") if rand < (m.end_with?("$") ? 0.95 : 0.2)
  if rand < 0.15 # of the shapes of a few
    r = ->(c) { register.(c) }
    g = ->(names) { rand < 0.3 ? memory.() : names.sample }
    e = i386 ? %w[%eax %edi] : %w[%eax %edi %r9d]
    q = i386 ? e : e + %w[%rax %r10]
    return ["vpinsr#{%w[b w d q].sample} $#{rand(9)}, #{g.(q)}, #{r.("x")}, #{r.("x")}", "vpextr#{%w[b w d q].sample} $#{rand(9)}, #{r.("x")}, #{g.(q)}",
            "vextractps $#{rand(4)}, #{r.("x")}, #{g.(q)}", "vinsertps $#{rand(256)}, #{rand < 0.3 ? memory.() : r.("x")}, #{r.("x")}, #{r.("x")}",
            "vcvt#{%w[si usi].sample}2#{%w[ss sd].sample}#{["", "l", "q"].sample} #{g.(q)}, #{r.("x")}, #{r.("x")}",
            "vcvt#{["", "t"].sample}#{%w[ss sd].sample}2#{%w[si usi].sample}#{["", "l", "q"].sample} #{rand < 0.3 ? memory.() : r.("x")}, #{q.sample}",
            "v#{%w[blendvps blendvpd pblendvb].sample} #{r.(l)}, #{rand < 0.3 ? memory.() : r.(l)}, #{r.(l)}, #{r.(l)}"].sample
  end
  "#{m.sub(/[$%>]\z/, "")} #{ops.join(", ")}"
end

def atomics
  x = %w[x0 x2 x7 x30 xzr]
  w = %w[w1 w4 w9 wzr]
  r = rand < 0.5 ? x : w
  general = -> { rand < 0.95 ? r.sample : (x + w).sample }
  base = ["[x2]", "[sp]", "[x3,#0]", "[x0]", "[x0, #8]"].sample
  size = ["", "b", "h"].sample
  order = ["", "a", "l", "al"].sample
  case rand(10)
  when 0..2 then "#{%w[ldadd ldclr ldeor ldset ldsmax ldsmin ldumax ldumin swp cas].sample}#{order}#{size} #{general.()}, #{general.()}, #{base}"
  when 3 then "#{%w[stadd stclr steor stset stsmax stsmin stumax stumin].sample}#{order}#{size} #{general.()}, #{base}"
  when 4
    a, b = Array.new(2) { rand(15) }
    c = rand < 0.5 ? "x" : "w"
    "casp#{order} #{c}#{a}, #{c}#{a + 1}, #{c}#{b}, #{c}#{b + 1}, #{base}"
  when 5 then rand < 0.5 ? "#{%w[ldxp ldaxp].sample} #{general.()}, #{general.()}, #{base}" : "#{%w[stxp stlxp].sample} #{w.sample}, #{general.()}, #{general.()}, #{base}"
  when 6 then "crc32#{%w[b h w x cb ch cw cx].sample} #{w.sample}, #{w.sample}, #{(x + w).sample}"
  when 7, 8
    t = %w[8b 16b 4h 8h 2s 4s 1d 2d b h s d].sample
    n = rand(1..4)
    s = rand(32)
    list = rand < 0.5 && n > 1 ? "v#{s}.#{t}-v#{(s + n - 1) % 32}.#{t}" : Array.new(n) { |i| "v#{(s + i) % 32}.#{t}" }.join(", ")
    lane = t.size == 1 ? "[#{rand(16)}]" : ""
    elem = { "b" => 1, "h" => 2, "s" => 4, "d" => 8 }[t[-1]]
    post = ["", "", ", x5", ", ##{elem * n}", ", ##{8 * n}", ", ##{16 * n}"].sample
    "#{%w[ld st].sample}#{rand < 0.8 ? n : rand(1..4)}#{"r" if rand < 0.2} {#{list}}#{lane}, [#{%w[x1 sp].sample}]#{post}"
  else
    [-> { "prfm #{%w[pld pli pst].sample}l#{rand(1..3)}#{%w[keep strm].sample}, #{["[x1]", "[x1, #64]", "[x1, #7]", "[x1, #-8]", "[x1, x2, lsl #3]"].sample}" },
     -> { "#{%w[dc ic].sample} #{%w[zva cvac cvau civac ivac isw csw cisw ivau].sample}, x#{rand(31)}" },
     -> { "mrs x#{rand(31)}, #{%w[midr_el1 ctr_el0 dczid_el0 cntvct_el0 fpcr nzcv daif s3_3_c13_c0_2 s3_0_c15_c2_7].sample}" },
     -> { "msr #{%w[midr_el1 tpidr_el0 cntvct_el0 fpcr nzcv s3_3_c13_c0_2].sample}, x#{rand(31)}" }].sample.()
  end
end

SVE = %w[add sub sqadd uqadd sqsub uqsub fadd fsub fmul zip1 zip2 uzp1 uzp2 trn1 trn2 tbl subr smax umax smin umin sabd uabd mul smulh umulh sdiv udiv
         sdivr udivr orr eor and bic asr lsr lsl fsubr fmaxnm fminnm fmax fmin fabd fscale fdivr fdiv abs neg cls clz cnt cnot fabs fneg not sxtb uxtb sxth
         uxth sxtw uxtw revb revh revw rbit frintn frintp frintm frintz frinta frintx frinti fsqrt rev scvtf ucvtf fcvtzs fcvtzu mla mls mad msb fmla fmls
         fnmla fnmls fmad fmsb fnmad fnmsb cmpeq cmpne cmpge cmpgt cmphi cmphs cmple cmplt cmplo cmpls fcmeq fcmne fcmge fcmgt fcmle fcmlt fcmuo saddv uaddv
         smaxv umaxv sminv uminv orv eorv andv faddv fmaxnmv fminnmv fmaxv fminv sel sunpklo sunpkhi uunpklo uunpkhi sdot udot].freeze
def sve
  sizes = %w[b h s d]
  t = sizes.sample
  z = ->(s = rand < 0.95 ? t : sizes.sample) { "z#{rand(32)}.#{s}" }
  pr = ->(s) { "p#{rand(16)}.#{s}" }
  g = "p#{rand(rand < 0.9 ? 8 : 16)}"
  x = -> { %w[x0 x9 x30 xzr].sample }
  w = -> { %w[w0 w9 w30 wzr].sample }
  xw = rand < 0.5 ? x : w
  small = [0, 1, 7, 8, 15, 16, -1, -8, -16, -17, 31, 32, 63, 64, 127, 128, 255, 256, 512, 0x7f00, -128, -256].sample
  pattern = %w[all pow2 vl1 vl8 vl16 vl256 mul3 mul4].sample
  at = [["", ", #1, mul vl", ", #-8, mul vl", ", #7, mul vl", ", #8, mul vl", ", #255, mul vl", ", #-256, mul vl", ", #0"].sample, ", x3", ", x3, lsl ##{rand(4)}", ", xzr"].sample
  mem = "[#{%w[x1 sp].sample}#{at}]"
  size = %w[b h w d].sample
  case rand(24)
  when 0..7
    m = SVE.sample
    d = z.()
    [-> { "#{m} #{d}, #{z.()}, #{z.()}" }, -> { "#{m} #{d}, #{g}/m, #{d}, #{z.()}" }, -> { "#{m} #{d}, #{g}/#{rand < 0.9 ? "m" : "z"}, #{z.()}" },
     -> { "#{m} #{d}, #{g}/m, #{z.()}, #{z.()}" }, -> { "#{m} #{pr.(t)}, #{g}/z, #{z.()}, #{z.()}" }, -> { "#{m} #{pr.(t)}, #{g}/z, #{z.()}, ##{small}" }].sample.()
  when 8 then "#{SVE.grep(/v\z/).sample} #{rand < 0.4 ? "d" : t}#{rand(32)}, #{g}, #{z.()}"
  when 9 then "#{%w[and bic eor orr orn nor nand ands bics eors orrs orns nors nands].sample} #{pr.("b")}, p#{rand(16)}/z, #{pr.("b")}, #{pr.("b")}"
  when 10 then ["ptest p#{rand(16)}, #{pr.("b")}", "sel #{z.()}, p#{rand(16)}, #{z.()}, #{z.()}", "sel #{pr.("b")}, p#{rand(16)}, #{pr.("b")}, #{pr.("b")}", "pfalse #{pr.(t)}"].sample
  when 11 then "#{%w[ptrue ptrues].sample} #{pr.(t)}#{", #{pattern}" if rand < 0.6}"
  when 12 then "#{%w[whilelt whilele whilelo whilels].sample} #{pr.(t)}, #{xw.()}, #{xw.()}"
  when 13 then "#{%w[cnt inc dec].sample}#{size} #{x.()}#{", #{pattern}" if rand < 0.7}#{", mul ##{rand(18)}" if rand < 0.3}"
  when 14 then ["cntp #{x.()}, p#{rand(16)}, #{pr.(t)}", "incp #{x.()}, #{pr.(t)}", "decp #{x.()}, #{pr.(t)}", "rdvl #{x.()}, ##{small}", "addvl #{%w[x1 sp xzr].sample}, #{%w[x1 sp].sample}, ##{small}", "addpl x1, sp, ##{small}"].sample
  when 15 then "mov #{pr.("b")}, #{pr.("b")}" # (GNU as warns of what follows a movprfx)
  when 16 then "#{%w[dup mov].sample} #{z.()}, #{["#{xw.()}", "sp", "wsp", "##{small}", "##{small}, lsl #8", "#{z.()}[#{rand(66)}]", z.(), "#{g}/m, #{z.()}"].sample}"
  when 17 then "index #{z.()}, #{[xw.(), "##{small}"].sample}, #{[xw.(), "##{small}"].sample}"
  when 18 then "#{%w[add sub mul lsl lsr asr].sample} #{d = z.()}, #{rand < 0.8 ? d : z.()}, ##{small}#{", lsl #8" if rand < 0.2}"
  when 19 then "#{%w[ldr str].sample} #{%w[z p].sample}#{rand(16)}, #{mem}"
  when 20, 21 then "#{%w[ld1b ld1sb ld1h ld1sh ld1w ld1sw ld1d].sample} {#{z.()}}, #{g}/z, #{mem}"
  when 22 then "st1#{size} {#{z.()}}, #{g}, #{mem}"
  else ["tbl #{z.()}, {#{z.()}}, #{z.()}", "#{%w[sdot udot].sample} z1.#{t}, z2.#{%w[b h].sample}, z3.b", "#{%w[sunpklo uunpkhi].sample} z1.#{t}, z2.#{sizes.sample}",
        "#{%w[and orr eor bic].sample} #{z.("d")}, #{z.("d")}, #{z.("d")}", "smax v1.4s, v2.4s, v3.4s"].sample
  end
end

X86 = %w[in out push pop mov lgdt lidt sgdt sidt invlpg movs stos lods scas cmps pushf popf wbinvd wrmsr rdmsr clts].freeze
X86_16 = %w[add or and sub cmp xor test mov mov lea imul shl shr sar rol inc dec neg not mul div xchg cmpxchg xadd bt bts bsf bswap shld movzb movzw movsb movsw
            call jmp ret leave cltd cwtl cwtd cbtw cpuid int pushal popal nop hlt fninit fnstcw fldcw sete cmovne cmpxchg8b fldl rdtsc jne].freeze
def x86(wide, code16)
  m = (code16 ? X86 + X86_16 + X86_16 : X86).sample
  regs = [%w[%al %ah %cl %bl %dl], %w[%ax %dx %cx %si %bp], %w[%eax %edx %ebx %esp %edi], wide ? %w[%rax %r9 %rdi %r9d %r10w] : %w[%eax %ecx]]
  size = rand(4)
  reg = -> { regs[rand < 0.8 ? size : rand(4)].sample }
  a = wide ? "r" : "e"
  mem = -> { ["(%#{a}ax)", "4(%#{a}bp)", "foo", "foo+4", "(%#{a}cx,%#{a}bx,4)", "300(%#{a}sp)", "0x1234", "-4", "foo(%#{a}dx)", "%fs:4(%#{a}ax)", "%gs:foo", "%es:(%#{a}di)", "%cs:8(%#{a}bx)", "8(,%#{a}bx,2)"].sample }
  imm = -> { "$#{[0, 1, 4, 127, 128, 255, 300, -1, -200, 65_535, 0x12345].sample}" }
  sreg = -> { %w[%ds %es %fs %gs %ss %cs].sample }
  any = -> { [reg, reg, reg, mem, mem, imm, imm, sreg, -> { %w[%dx %cr0 %cr2 %cr3 %cr4 *%eax *(%eax) *foo foo %cl].sample }].sample.() }
  suffix = rand < 0.3 ? "" : rand < 0.8 ? %w[b w l q][size] : %w[b w l q].sample
  n = m.match?(/\A(in|out|test|cmp|add|or|and|sub|xor|mov|xchg|cmpxchg|xadd|bt|bts|bsf|lea|sh|sa|rol|imul|cmov)/) ? 2 : rand < 0.7 ? 1 : 0
  "#{"rep " if m.match?(/\A(movs|stos|cmps|scas)\z/) && rand < 0.5}#{m}#{suffix} #{Array.new(rand < 0.95 ? n : rand(4)) { any.() }.join(", ")}".strip
end

names = IO.popen([tool, "names"], &:readlines).map(&:chomp)
lines = macos ? File.readlines(kind.split(":", 2)[1], chomp: true).map(&:strip).uniq.sample(count.to_i) : Array.new(count.to_i) { kind == "code16" || kind.start_with?("system") ? x86(kind == "system", kind == "code16") : kind == "atomics" ? atomics : kind == "sve" ? sve : avx512(names, arch == "i386") }.uniq
ours = IO.popen([tool, arch, prefix], "r+") do |p|
  writer = Thread.new { p.puts(lines); p.close_write }
  p.readlines(chomp: true).tap { writer.join }
end
abort "lines.rb: #{tool} failed" unless ours.size == lines.size
Dir.mktmpdir do |d|
  source = ->(ls) { prefix + ls.map { |l| "\t#{l}\n" }.join }
  File.write("#{d}/all.s", source.(lines))
  errors = IO.popen([as, *opts, "-o", "#{d}/all.o", "#{d}/all.s", err: [:child, :out]], &:read)
  wrong = {}
  errors.scan(/all\.s:(\d+):(?:\d+:)? ((?:error|warning).*)/i) { wrong[$1.to_i - 1 - prefix.count("\n")] ||= $2 }
  # (GNU as has no check of the two sizes here)
  lines.each_with_index { |l, i| wrong[i] ||= "bad" if l.match?(/\Avcvttps2dq %([xy])mm\d+, %(?!\1)[xy]mm|\Avcvtu?si2s[sd](?:l %r(?!\d+d)|q %(?:e|r\d+d))/) }
  over, under, both = [], [], []
  lines.each_index { |i| (ours[i] == "1" ? (wrong[i] ? over : both) : wrong[i] ? [] : under) << i }
  over.first(10).each { |i| puts "taken, but GNU as: #{lines[i]}: #{wrong[i]}" }
  under.first(10).each { |i| puts "refused: #{lines[i]}" } unless subset
  bytes = lambda do |ls|
    File.write("#{d}/a.s", source.(ls))
    system(as, *opts, "-o", "#{d}/g.o", "#{d}/a.s", exception: true)
    system(qbe_as, "--arch=#{arch.delete_prefix("macos-")}", *(macos ? ["--format=macho"] : []), "-o", "#{d}/q.o", "#{d}/a.s", exception: true)
    next %w[g q].map { |o| b = File.binread("#{d}/#{o}.o"); b[b[152, 4].unpack1("V"), b[144, 8].unpack1("Q<")] } if macos # (its first section)
    %w[g q].map { |o| system(as.sub(/as\z/, "objcopy"), "-O", "binary", "-j", ".text", "#{d}/#{o}.o", "#{d}/#{o}.bin", exception: true); File.binread("#{d}/#{o}.bin") }
  end
  code = bytes.(both.map { |i| lines[i] })
  same = code[0] == code[1]
  unless same # find one
    ls = both.map { |i| lines[i] }
    ls = (h = ls.first(ls.size / 2)).then { |x| (y = bytes.(x))[0] == y[1] ? ls.drop(ls.size / 2) : h } while ls.size > 1
    puts "differs: #{ls[0]}: #{bytes.(ls).map { |b| b.unpack1("H*") }.join(" / ")}"
  end
  puts "#{lines.size} statements, #{both.size} taken by both (#{code[0].size} bytes)"
  exit 1 if !same || over.any? || (under.any? && !subset) || both.empty?
end
