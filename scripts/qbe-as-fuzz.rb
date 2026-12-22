#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Random x86-64 sources for scripts/qbe-as-check.rb, of the forms qbe-as takes: every instruction form QBE and Path B
# use, and functions that stress branch relaxation, alignment, unwind and line tables, symbols and sections.
# Usage: scripts/qbe-as-fuzz.rb DIR [COUNT] [SEED]
require "fileutils"

class Gen
  B = %w[al cl dl bl sil dil bpl spl r8b r9b r12b r13b r15b].freeze
  W = %w[ax cx dx bx sp bp si di r8w r9w r12w r13w r15w].freeze
  L = %w[eax ecx edx ebx esp ebp esi edi r8d r9d r12d r13d r15d].freeze
  Q = %w[rax rcx rdx rbx rsp rbp rsi rdi r8 r9 r12 r13 r15].freeze
  REGS = { "b" => B, "w" => W, "l" => L, "q" => Q }.freeze
  CC = %w[o no b c nae nb nc ae e z ne nz be na nbe a s ns p pe np po l nge nl ge le ng nle g].freeze
  PACKED = %w[andps andpd andnps orps xorps xorpd unpcklps unpckhpd sqrtps sqrtpd addps addpd subps mulpd divps minps
              maxpd cvtdq2ps cvttps2dq cvtps2pd cvtpd2ps cvtdq2pd haddps punpcklbw punpckhwd punpckldq punpcklqdq packsswb
              packuswb packssdw pcmpgtb pcmpgtd pcmpeqb pcmpeqw pcmpeqd paddb paddw paddd paddq psubb psubw psubd psubq
              pmullw pmulhw pmuludq pmaddwd psadbw pand pandn por pxor paddusb psubsw pminub pmaxsw pavgb pshufb pabsd
              ptest pmulld pminsd pmaxud packusdw pcmpeqq pcmpgtq pmovsxbw pmovzxwd rsqrtps rcpps].freeze
  VEX3 = %w[vaddps vaddpd vsubps vmulpd vdivps vandps vxorps vpaddb vpaddd vpaddq vpsubw vpmullw vpmulld vpand vpor
            vpxor vpcmpeqb vpcmpgtd vpshufb vpunpcklbw vpackuswb vpmaddwd vminps vmaxpd].freeze

  def initialize(seed)
    @r = Random.new(seed)
    @n = 0
  end

  def pick(*a) = a[@r.rand(a.size)]
  def reg(s) = "%#{pick(*REGS[s])}"
  def xmm = "%xmm#{@r.rand(16)}"
  def ymm = "%ymm#{@r.rand(16)}"
  def size(byte: true) = byte ? pick("b", "w", "l", "q") : pick("w", "l", "q")
  def sym = pick("ext", "glob", "loc", "tab", ".Lc", "hid", "wk")

  def disp = pick("", "0", "1", "-1", "8", "-8", "127", "128", "-128", "-129", "4096", @r.rand(-70000..70000).to_s, "2147483647")

  def mem
    b = reg("q")
    i = "%#{pick(*(Q - ["rsp"]))}"
    a = pick("#{disp}(#{b})", "#{disp}(#{b})", "#{disp}(#{b}, #{i}, #{pick(1, 2, 4, 8)})", "#{disp}(#{b},#{i})", "#{disp}(,#{i},#{pick(2, 4, 8)})",
             "#{sym}(%rip)", "#{sym}+#{@r.rand(1..90)}(%rip)", "#{sym}-#{@r.rand(1..9)}(%rip)", "#{sym}(#{b})", "#{sym}+4(,#{i},8)")
    @r.rand(12).zero? ? "%#{pick("f", "g")}s:#{a}" : a
  end

  def rm(s) = @r.rand(2).zero? ? mem : reg(s)
  def xm = @r.rand(2).zero? ? mem : xmm

  def imm(s)
    bits = { "b" => 8, "w" => 16, "l" => 32, "q" => 32 }[s]
    lo = -(1 << (bits - 1))
    hi = s == "q" ? -lo - 1 : (1 << bits) - 1
    pick(0, 1, -1, 127, -128, lo, hi, @r.rand(lo..hi), @r.rand(-200..200).clamp(lo, hi), @r.rand(0..hi))
  end

  def two(op, s) # register to anything, anything to register, an immediate
    case @r.rand(4)
    when 0 then "#{op}#{s} #{reg(s)}, #{rm(s)}"
    when 1 then "#{op}#{s} #{mem}, #{reg(s)}"
    else "#{op}#{s} $#{imm(s)}, #{rm(s)}"
    end
  end

  def integer
    s = size
    t = size(byte: false)
    case @r.rand(28)
    when 0..4 then two("mov", s)
    when 5..8 then two(pick(*%w[add or adc sbb and sub xor cmp]), s)
    when 9 then pick("test#{s} #{reg(s)}, #{rm(s)}", "test#{s} $#{imm(s)}, #{rm(s)}")
    when 10 then "lea#{t} #{disp}(#{reg("q")}, #{reg("q").sub("rsp", "rax")}, #{pick(1, 2, 4, 8)}), #{reg(t)}"
    when 11 then pick("leaq #{sym}(%rip), #{reg("q")}", "leaq #{sym}@tlsgd(%rip), %rdi".sub(/(glob|loc|tab|hid|wk|\.Lc|ext)@/, "ext_tls@"))
    when 12
      f, t = pick(%w[b w], %w[b l], %w[b q], %w[w l], %w[w q], %w[l q])
      op = f == "l" ? "movslq" : "mov#{pick("z", "s")}#{f}#{t}"
      "#{op} #{rm(f)}, #{reg(t)}"
    when 13 then pick("imul#{t} #{rm(t)}, #{reg(t)}", "imul#{t} $#{imm(t)}, #{rm(t)}, #{reg(t)}", "imul#{t} $#{imm(t)}, #{reg(t)}")
    when 14, 15 then "#{pick(*%w[rol ror rcl rcr shl sal shr sar])}#{s} #{pick("%cl", "$1", "$#{@r.rand(0..63)}")}, #{rm(s)}"
    when 16 then "sh#{pick("l", "r")}d#{t} #{pick("%cl", "$#{@r.rand(0..31)}")}, #{reg(t)}, #{rm(t)}"
    when 17 then "#{pick("", "", "lock ")}#{pick("not", "neg", "inc", "dec")}#{s} #{mem}"
    when 18 then "#{pick(*%w[not neg mul imul div idiv inc dec])}#{s} #{rm(s)}"
    when 19 then pick("xchg#{s} #{reg(s)}, #{rm(s)}", "xchg#{s} #{mem}, #{reg(s)}", "lock xadd#{s} #{reg(s)}, #{mem}", "lock cmpxchg#{s} #{reg(s)}, #{mem}", "cmpxchg16b #{mem}")
    when 20 then pick("bt#{pick("", "s", "r", "c")}#{t} $#{@r.rand(0..63)}, #{rm(t)}", "bt#{pick("", "s", "r", "c")}#{t} #{reg(t)}, #{rm(t)}")
    when 21 then "set#{pick(*CC)} #{rm("b")}"
    when 22 then "cmov#{pick(*CC)} #{rm(t)}, #{reg(t)}"
    when 23 then "#{pick(*%w[bsf bsr popcnt tzcnt lzcnt])}#{t} #{rm(t)}, #{reg(t)}"
    when 24 then pick("pushq #{rm("q")}", "popq #{rm("q")}", "pushq $#{imm("q")}", "bswapl #{reg("l")}", "bswapq #{reg("q")}")
    when 25 then pick("movabsq $#{@r.rand(-(1 << 63)...(1 << 64))}, #{reg("q")}", "movabsq $#{sym}, #{reg("q")}", "movq $#{@r.rand(-(1 << 63)...(1 << 64))}, #{reg("q")}", "movl $#{sym}, #{reg("l")}", "movl $#{sym}+8, #{reg("l")}")
    when 26 then pick("#{pick("mov", "add", "cmp", "sub", "xor", "and", "or")}q #{sym}@gotpcrel(%rip), #{reg("q")}", "movl #{sym}@gotpcrel(%rip), #{reg("l")}", "testq #{reg("q")}, #{sym}@gotpcrel(%rip)", "movq ext_tls@gottpoff(%rip), #{reg("q")}", "movl %fs:ext_tls@tpoff, #{reg("l")}", "movq %fs:0, #{reg("q")}")
    else pick(*%w[cltd cqto cltq cwtl cwtd leave ud2 nop mfence lfence pause rdtsc cpuid syscall endbr64 ret hlt], "rep movsb", "rep stosq", "repne scasb", "repz ret", "repe cmpsb")
    end
  end

  def vector
    s = pick("l", "q")
    k = pick("ss", "sd")
    case @r.rand(17)
    when 0, 1 then "#{pick(*PACKED)} #{xm}, #{xmm}"
    when 2, 3 then "#{pick(*%w[add sub mul div min max sqrt])}#{k} #{xm}, #{xmm}"
    when 4 then "#{pick("ucomis", "comis")}#{k[1]} #{xm}, #{xmm}"
    when 5 then "cvtsi2#{k}#{s} #{rm(s)}, #{xmm}"
    when 6 then "cvt#{pick("", "t")}#{k}2si#{s} #{xm}, #{reg(s)}"
    when 7 then "#{pick("cvtss2sd", "cvtsd2ss")} #{xm}, #{xmm}"
    when 8, 9
      op = pick(*%w[movss movsd movaps movups movapd movdqa movdqu])
      pick("#{op} #{xm}, #{xmm}", "#{op} #{xmm}, #{mem}")
    when 10 then pick("movd #{rm("l")}, #{xmm}", "movd #{xmm}, #{rm("l")}", "movq #{rm("q")}, #{xmm}", "movq #{xmm}, #{rm("q")}", "movq #{xmm}, #{xmm}")
    when 11 then "#{pick(*%w[psllw pslld psllq psrlw psrld psrlq psraw psrad])} #{pick("$#{@r.rand(0..63)}", xmm)}, #{xmm}"
    when 12 then pick("#{pick(*%w[pshufd pshuflw pshufhw shufps shufpd palignr roundps cmppd])} $#{@r.rand(0..15)}, #{xm}, #{xmm}", "pslldq $4, #{xmm}", "psrldq $8, #{xmm}")
    when 13 then pick("pmovmskb #{xmm}, #{reg("l")}", "movmskps #{xmm}, #{reg("l")}", "movmskpd #{xmm}, #{reg("l")}", "mov#{pick("l", "h")}p#{k[1]} #{mem}, #{xmm}", "movhlps #{xmm}, #{xmm}")
    when 14 then r = pick(:xmm, :ymm)
                 "#{pick(*VEX3)} #{pick(send(r), mem)}, #{send(r)}, #{send(r)}"
    when 15 then r = pick(:xmm, :ymm)
                 op = pick(*%w[vmovups vmovaps vmovupd vmovdqu vmovdqa])
                 pick("#{op} #{send(r)}, #{mem}", "#{op} #{pick(send(r), mem)}, #{send(r)}", "vpbroadcast#{pick("b", "w", "d", "q")} #{xm}, #{send(r)}", "vzeroupper", "vextracti128 $1, #{ymm}, #{xm}")
    else pick("fldt #{mem}", "fstpt #{mem}", "fldl #{mem}", "flds #{mem}", "fstpl #{mem}", "fildq #{mem}", "fistpq #{mem}", "fnstcw #{mem}", "fldcw #{mem}", "fchs", "fld1", "fldz", "fxch", "fxch %st(3)", "fstp %st(1)", "fld %st(2)")
    end
  end

  def insn = @r.rand(3).zero? ? vector : integer

  def branch(labels)
    t = pick(*labels)
    case @r.rand(12)
    when 0..5 then "j#{pick(*CC)} #{t}"
    when 6..8 then "jmp #{t}"
    when 9 then "#{pick("call", "callq")} #{pick(sym, "#{sym}@plt", "#{sym}@PLT", t, "*#{reg("q")}", "*#{mem}", "*ext@gotpcrel(%rip)")}"
    when 10 then "jmp #{pick("ext", "glob", "loc", "hid", "ext@plt", "*#{reg("q")}", "*tab(,%rax,8)")}"
    else "j#{pick(*CC)} #{pick("ext", "glob", "loc", "wk", "ext+4")}"
    end
  end

  def data(labels)
    v = pick(@r.rand(-128..255).to_s, "0x#{@r.rand(256).to_s(16)}")
    pick(".byte #{v}", ".byte #{v}, 1, 2", ".short #{v}", ".long #{v}", ".quad #{v}", ".quad #{sym}", ".quad #{sym}+#{@r.rand(99)}", ".quad #{pick(*labels)}",
         ".long #{sym}-.", ".long #{pick(*labels)}-#{labels[0]}", ".uleb128 #{pick(*labels)}-#{labels[0]}", ".sleb128 #{labels[0]}-#{pick(*labels)}",
         ".uleb128 #{@r.rand(1 << 40)}", ".sleb128 #{@r.rand(-(1 << 40)..(1 << 40))}", ".ascii \"a\\\\b\\n\\\"\\0#{"z" * @r.rand(9)}\"", ".string \"s\\101\"",
         ".zero #{@r.rand(1..40)}", ".fill #{@r.rand(1..9)}, 1, #{@r.rand(256)}")
  end

  def function(kind)
    @n += 1
    f = "f#{@n}"
    labels = Array.new(@r.rand(2..14)) { |i| ".L#{@n}_#{i}" }
    out = []
    comdat = @r.rand(5).zero?
    out << (comdat ? "\t.section .text.#{f},\"axG\",@progbits,#{f},comdat" : pick("\t.text", "\t.text", "\t.section .text.x,\"ax\"", "\t.section .text.startup,\"ax\",@progbits"))
    out << "\t.p2align 4" if @r.rand(3) > 0
    out << (comdat ? "\t.weak #{f}" : "\t.globl #{f}") if comdat || @r.rand(2).zero?
    out << "\t#{pick(".hidden", ".protected")} #{f}" if @r.rand(8).zero?
    out << "\t.type #{f}, @function" << "#{f}:"
    cfi = @r.rand(3) > 0
    if cfi
      out << "\t.cfi_startproc"
      out << "\t.cfi_personality 0x9b, DW.ref.__gxx_personality_v0" << "\t.cfi_lsda 0x1b, .Lc" if @r.rand(3).zero?
      out << "\tpushq %rbp" << "\t.cfi_def_cfa_offset 16" << "\t.cfi_offset %rbp, -16" << "\tmovq %rsp, %rbp" << "\t.cfi_def_cfa_register %rbp"
    end
    remembered = false
    labels.each do |l|
      out << "\t.p2align #{pick(3, 4, 4, 5, 6)}#{pick("", "", ",,10", ",0x90", ",,7")}" if @r.rand(4).zero?
      out << "#{l}:"
      out << "\t#{pick(".loc 1 #{@r.rand(1..400)}", ".loc #{pick(1, 2)} #{@r.rand(1..90)} #{@r.rand(1..70)}", ".loc 1 7 1 discriminator 2", ".loc 1 9 is_stmt 0")}" if @lines
      if cfi && @r.rand(4).zero?
        out << (remembered ? "\t.cfi_restore_state" : "\t.cfi_remember_state")
        remembered = !remembered
        out << pick("\t.cfi_offset %rbx, -24", "\t.cfi_offset 12, -#{8 * @r.rand(3..40)}", "\t.cfi_def_cfa %rsp, 8", "\t.cfi_adjust_cfa_offset 8", "\t.cfi_escape 0x2e, 0x10")
      end
      @r.rand(kind == :far ? 60 : 12).times do
        out << "\t#{@r.rand(100) < (kind == :insn ? 5 : 45) ? branch(labels) : insn}"
      end
      out << "\t#{data(labels)}" if @r.rand(9).zero?
      out << "\t.skip #{@r.rand(1..140)}, 0x90" if kind != :insn && @r.rand(5).zero?
      out << "\tret" if @r.rand(4).zero?
    end
    out << "\t.cfi_restore_state" if remembered
    out << "\t.cfi_endproc" if cfi
    out << "\t.size #{f}, .-#{f}"
    if @r.rand(3).zero?
      out << "\t.section .rodata" << "\t.balign 8"
      labels.each { |l| out << "\t.quad #{l}" }
      labels.each { |l| out << "\t.long #{l}-#{labels[0]}" }
    end
    out << "\t.#{pick("globl", "weak", "local")} a#{@n}".sub(/\t\.local.*/, "") << "\t.set a#{@n}, #{f}#{pick("", "", "+1")}" if !comdat && @r.rand(5).zero?
    out
  end

  def file
    @n = 0
    @lines = @r.rand(3).zero?
    out = []
    out << "\t.file 1 \"dir/a.c\"" << "\t.file 2 \"/usr/b.h\"" if @lines
    out << "\t.hidden hid" << "\t.weak wk" << "\t.globl glob"
    kind = pick(:insn, :insn, :near, :near, :far)
    parts = Array.new(@r.rand(1..6)) { function(kind) }
    parts << ["\t.data", "\t.balign 8", "glob:", "\t.quad glob, loc+4, f1", "\t.type loc, @object", "loc:\t.long 1, 2", "\t.size loc, 8", "hid:\t.byte 1"]
    parts << ["\t.section .rodata.cst8,\"aM\",@progbits,8", "\t.p2align 3", ".Lc:", "\t.quad 0x#{@r.rand(1 << 60).to_s(16)}", "\t.section .data.rel.ro,\"aw\"", "tab:\t.quad f1, .Lc, ext"]
    parts << ["\t.comm com#{@r.rand(9)},#{@r.rand(1..99)},#{pick(1, 4, 16)}", "\t.local lcom", "\t.comm lcom,#{@r.rand(1..99)},#{pick(1, 8, 32)}", "\t.text", "\tleaq lcom(%rip), %rax"] if @r.rand(2).zero?
    parts << ["\t.section .tdata,\"awT\",@progbits", "\t.globl tv", "tv:\t.long 3", "\t.section .tbss,\"awT\",@nobits", "\t.balign 8", "tb:\t.zero 8", "\t.text", "\tmovq %fs:tb@tpoff+4, %rax", "\tmovl %fs:tv@tpoff, %eax", "\tleaq tb@tlsld(%rip), %rdi", "\tcall __tls_get_addr@plt", "\tleaq tb@dtpoff(%rax), %rcx"] if @r.rand(3).zero?
    out.concat(parts.shuffle(random: @r).flatten)
    out << "\t.section .note.GNU-stack,\"\",@progbits" if @r.rand(2).zero?
    out.join("\n") + "\n"
  end
end

if $PROGRAM_NAME == __FILE__
  dir, count, seed = ARGV
  abort "usage: qbe-as-fuzz.rb DIR [COUNT] [SEED]" unless dir
  FileUtils.mkdir_p(dir)
  seed = (seed || 1).to_i
  (count || 200).to_i.times { |i| File.write(File.join(dir, format("f%05d.s", i)), Gen.new(seed * 1_000_003 + i).file) }
end
