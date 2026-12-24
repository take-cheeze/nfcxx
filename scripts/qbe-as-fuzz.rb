#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Random x86-64, i386, arm64 or riscv64 sources for scripts/qbe-as-check.rb, of the forms qbe-as takes: every instruction form QBE and Path B
# use, and functions that stress branch relaxation, alignment, unwind and line tables, symbols and sections.
# Usage: scripts/qbe-as-fuzz.rb [--arch=x86_64|i386|arm64|riscv64] DIR [COUNT] [SEED]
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
  def reg(s) = "%#{pick(*self.class::REGS[s])}"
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

  def code_data(labels) = data(labels)
  def skip = ".skip #{@r.rand(1..140)}, 0x90"
  def padding = "\t.p2align #{pick(3, 4, 4, 5, 6)}#{pick("", "", ",,10", ",0x90", ",,7")}"
  def prologue = ["\tpushq %rbp", "\t.cfi_def_cfa_offset 16", "\t.cfi_offset %rbp, -16", "\tmovq %rsp, %rbp", "\t.cfi_def_cfa_register %rbp"]
  def cfi_insn = pick("\t.cfi_offset %rbx, -24", "\t.cfi_offset 12, -#{8 * @r.rand(3..40)}", "\t.cfi_def_cfa %rsp, 8", "\t.cfi_adjust_cfa_offset 8", "\t.cfi_escape 0x2e, 0x10")
  def lcom_use = "\tleaq lcom(%rip), %rax"
  def tls_use = ["\tmovq %fs:tb@tpoff+4, %rax", "\tmovl %fs:tv@tpoff, %eax", "\tleaq tb@tlsld(%rip), %rdi", "\tcall __tls_get_addr@plt", "\tleaq tb@dtpoff(%rax), %rcx"]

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
      out.concat(prologue)
    end
    remembered = false
    labels.each do |l|
      out << padding if @r.rand(4).zero?
      out << "#{l}:"
      out << "\t#{pick(".loc 1 #{@r.rand(1..400)}", ".loc #{pick(1, 2)} #{@r.rand(1..90)} #{@r.rand(1..70)}", ".loc 1 7 1 discriminator 2", ".loc 1 9 is_stmt 0")}" if @lines
      if cfi && @r.rand(4).zero?
        out << (remembered ? "\t.cfi_restore_state" : "\t.cfi_remember_state")
        remembered = !remembered
        out << cfi_insn
      end
      @r.rand(kind == :far ? 60 : 12).times do
        out << "\t#{@r.rand(100) < (kind == :insn ? 5 : 45) ? branch(labels) : insn}"
      end
      out << "\t#{code_data(labels)}" if @r.rand(9).zero?
      out << "\t#{skip}" if kind != :insn && @r.rand(5).zero?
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
    parts << ["\t.comm com#{@r.rand(9)},#{@r.rand(1..99)},#{pick(1, 4, 16)}", "\t.bss", "zb: .zero #{@r.rand(0..9)}", "\t.local lcom", "\t.comm lcom,#{@r.rand(1..99)},#{pick(1, 8, 32)}", "\t.text", lcom_use] if @r.rand(2).zero?
    parts << ["\t.section .tdata,\"awT\",@progbits", "\t.globl tv", "tv:\t.long 3", "\t.section .tbss,\"awT\",@nobits", "\t.balign 8", "tb:\t.zero 8", "\t.text", *tls_use] if @r.rand(3).zero?
    out.concat(parts.shuffle(random: @r).flatten)
    out << "\t.section .note.GNU-stack,\"\",@progbits" if @r.rand(2).zero?
    out.join("\n") + "\n"
  end
end

# The same with 32-bit registers, less what is x86-64's alone.
class I386Gen < Gen
  REGS = { "b" => %w[al cl dl bl ah ch dh bh], "w" => W.first(8), "l" => L.first(8), "q" => L.first(8) }.freeze

  def xmm = "%xmm#{@r.rand(8)}"
  def ymm = "%ymm#{@r.rand(8)}"

  def mem
    b = reg("l")
    i = reg("l").sub("sp", "ax")
    d = pick(disp, disp, "0xfffffff8", "0x80001234")
    a = pick("#{disp}(#{b})", "#{d}(#{b})", "#{d}(#{b}, #{i}, #{pick(1, 2, 4, 8)})", "#{disp}(#{b},#{i})", "#{d}(,#{i},#{pick(2, 4, 8)})", sym, "#{sym}+#{@r.rand(1..90)}",
             "#{sym}-#{@r.rand(1..9)}", "0x#{@r.rand(1 << 32).to_s(16)}", "#{sym}(#{b})", "#{sym}+4(,#{i},8)")
    @r.rand(12).zero? ? "%#{pick("f", "g")}s:#{a}" : a
  end

  def insn
    return pick("pushl $#{sym}", "leal #{sym}, #{reg("l")}", "leal #{sym}+3(#{reg("l")}), #{reg("l")}", "pushfl", "popfl", "pushal", "popal", "leavel", "cmpxchg8b #{mem}", "addl $#{sym}, #{rm("l")}") if @r.rand(20).zero?
    loop do
      s = super.sub(/\A(push|pop)q /, "\\1l ").sub("bswapq", "bswapl").sub(", %esp, ", ", %eax, ")
      op = s.sub(/\A(rep|repz|repe|repne|lock) /, "")
      return s unless op =~ /\A(cqto|cltq|syscall|movslq|movabsq|cmpxchg16b)/ || s =~ /\Amovq .*, %e|%rip|%r[a-z0-9]|@|q %(e|[a-d][xlh]|[sbd][pi])/ || (op =~ /\A[a-z0-9]+q\b/ && op !~ /\A(p(?!opcnt)|v|fi|movq %xmm\d, |movq .*%xmm)/)
    end
  end

  def branch(labels)
    t = pick(*labels)
    case @r.rand(12)
    when 0..5 then "j#{pick(*CC)} #{t}"
    when 6..8 then "jmp #{t}"
    when 9 then "#{pick("call", "calll")} #{pick(sym, "ext@plt", "ext@PLT", t, "*#{reg("l")}", "*#{mem}")}"
    when 10 then "jmp #{pick("ext", "glob", "loc", "hid", "ext@plt", "*#{reg("l")}", "*tab(,%eax,4)")}"
    else "j#{pick(*CC)} #{pick("ext", "glob", "loc", "wk", "ext+4")}"
    end
  end

  def data(labels) = super.sub(/\.quad (?=[A-Za-z.])/, ".long ")
  def prologue = ["\tpushl %ebp", "\t.cfi_def_cfa_offset 8", "\t.cfi_offset %ebp, -8", "\tmovl %esp, %ebp", "\t.cfi_def_cfa_register %ebp"]
  def cfi_insn = pick("\t.cfi_offset %ebx, -12", "\t.cfi_offset 6, -#{4 * @r.rand(3..40)}", "\t.cfi_def_cfa %esp, 4", "\t.cfi_adjust_cfa_offset 4", "\t.cfi_escape 0x2e, 0x10")
  def lcom_use = "\tmovl lcom, %eax"
  def tls_use = []
  def file = super.gsub(/\.quad (?=[A-Za-z.])/, ".long ")
end

# The forms of arm64.cpp: valid ones, as a source with one that qbe-as refuses tells nothing. (What only one of the two
# takes was found with random operands instead; the encoder's tables are the list of the mnemonics.)
class Arm64Gen < Gen
  CC = %w[eq ne cs hs cc lo mi pl vs vc hi ls ge lt gt le].freeze
  ARR = %w[8b 16b 4h 8h 2s 4s 2d].freeze
  SAME3 = { %w[add sub cmeq cmgt cmge cmhi cmhs zip1 zip2 uzp1 uzp2 trn1 trn2] => ARR, %w[mul smax smin umax umin] => ARR - ["2d"],
            %w[and bic orr orn eor] => %w[8b 16b], %w[fadd fsub fmul fdiv fcmeq fcmgt fcmge fmax fmin] => %w[2s 4s 2d] }.freeze

  def num = @r.rand(31)
  def reg(s) = @r.rand(12).zero? ? "#{s}zr" : "#{s}#{num}"
  def freg(s) = "#{s}#{@r.rand(32)}"
  def vec(a) = "v#{@r.rand(32)}.#{a}"
  def hash = pick("#", "#", "")
  def imm(range) = "#{hash}#{v = @r.rand(range); @r.rand(3).zero? && v >= 0 ? "0x#{v.to_s(16)}" : v}"
  def size = pick("w", "x")
  def bits(s) = s == "x" ? 64 : 32
  def cc = pick(*CC)

  def bitmask(s) # a run of ones, rotated, repeated
    n = pick(*[2, 4, 8, 16, 32, 64].select { |i| i <= bits(s) })
    ones = (1 << @r.rand(1...n)) - 1
    rot = @r.rand(n)
    e = ((ones << rot) | (ones >> (n - rot))) & ((1 << n) - 1)
    v = (0...bits(s) / n).sum { |i| e << (n * i) }
    "##{pick(v, "0x#{v.to_s(16)}", v[bits(s) - 1] == 1 ? v - (1 << bits(s)) : v)}"
  end

  def base = pick("sp", "x#{num}", "x#{num}")

  def mem(bytes)
    b = base
    lg = bytes.bit_length - 1
    pick("[#{b}]", "[#{b}, #{hash}#{bytes * @r.rand(4096)}]", "[#{b}, #{hash}#{bytes * @r.rand(40)}]", "[#{b}, #{imm(-256..255)}]", "[#{b}, #{imm(-256..255)}]!",
         "[#{b}], #{imm(-256..255)}", "[#{b}, #{reg("x")}]", "[#{b}, #{reg("x")}, #{pick("lsl", "sxtx")} ##{pick(0, lg)}]",
         "[#{b}, #{reg("w")}, #{pick("uxtw", "sxtw")}#{pick("", " ##{lg}", " #0", " #{lg}")}]", "[#{b}, #:lo12:#{sym}#{pick("", "+#{bytes * @r.rand(9)}")}]")
  end

  def memory
    case @r.rand(9)
    when 0..2 then s = pick(["w", 4], ["x", 8]); "#{pick("ldr", "str")} #{reg(s[0])}, #{mem(s[1])}"
    when 3 then s = pick(["b", 1], ["h", 2], ["s", 4], ["d", 8], ["q", 16]); "#{pick("ldr", "str")} #{freg(s[0])}, #{mem(s[1])}"
    when 4 then op, s, n = pick(["ldrb", "w", 1], ["strb", "w", 1], ["ldrh", "w", 2], ["strh", "w", 2], ["ldrsb", size, 1], ["ldrsh", size, 2], ["ldrsw", "x", 4]); "#{op} #{reg(s)}, #{mem(n)}"
    when 5, 6
      op = pick("ldp", "stp")
      r, n = pick([reg("x"), 8], [reg("w"), 4], [freg("s"), 4], [freg("d"), 8], [freg("q"), 16])
      r2 = pick(*(0..29).to_a)
      o = n * @r.rand(-64..63)
      "#{op} #{r}, #{r[0]}#{r2}, #{pick("[#{base}]", "[#{base}, #{hash}#{o}]", "[#{base}, #{hash}#{o}]!", "[#{base}], #{hash}#{o}")}"
    when 7 then pick("ldur #{reg(size)}, [#{base}, #{imm(-256..255)}]", "stur #{freg(pick("s", "d", "q"))}, [#{base}, #{imm(-256..255)}]", "ldpsw x1, x2, [#{base}, #{4 * @r.rand(-64..63)}]")
    else
      s = size
      pick("ld#{pick("xr", "axr", "ar")} #{reg(s)}, [#{base}]", "stlr#{pick("b", "h", "")} #{reg("w")}, [#{base}]", "st#{pick("", "l")}xr w#{@r.rand(9)}, #{s}#{@r.rand(10..19)}, [x#{@r.rand(20..30)}]")
    end
  end

  def address
    s = sym
    o = pick("", "", "+#{@r.rand(1..90)}")
    pick("adrp #{reg("x")}, #{s}#{o}", "add x#{num}, x#{num}, #:lo12:#{s}#{o}", "adrp #{reg("x")}, :got:#{s}", "ldr #{reg("x")}, [x#{num}, #:got_lo12:#{s}]",
         "adr #{reg("x")}, #{pick(s, "ext")}#{o}".sub(/adr (\w+), (?!ext|glob|wk)\S+/, 'adr \1, ext'),
         "adrp #{reg("x")}, :gottprel:ext_tls", "ldr #{reg("x")}, [x#{num}, #:gottprel_lo12:ext_tls]", "add x#{num}, x#{num}, #:tprel_hi12:ext_tls, lsl #12",
         "add x#{num}, x#{num}, #:tprel_lo12_nc:ext_tls#{o}", "mrs #{reg("x")}, tpidr_el0")
  end

  def integer
    s = size
    n = bits(s)
    r = -> { reg(s) }
    case @r.rand(20)
    when 0, 1 then "#{pick("add", "sub", "adds", "subs")} #{s}#{num}, #{s}#{num}, #{pick(imm(-4095..4095), "#{hash}#{@r.rand(4096) << 12}", "#{imm(0..4095)}, lsl #12")}"
    when 2, 3 then "#{pick(*%w[add sub adds subs])} #{r.()}, #{r.()}, #{r.()}#{pick("", "", ", #{pick("lsl", "lsr", "asr")} #{imm(0...n)}")}"
    when 4 then pick("add x#{num}, #{base}, #{reg("w")}, #{pick("uxtb", "uxth", "uxtw", "sxtb", "sxth", "sxtw")}#{pick("", " ##{@r.rand(5)}")}", "sub sp, sp, x#{num}", "add sp, sp, #{imm(0..4095)}", "add x1, sp, x2, lsl ##{@r.rand(1..4)}", "mov sp, x29", "mov x#{num}, sp")
    when 5, 6 then "#{pick(*%w[and orr eor ands])} #{s}#{num}, #{r.()}, #{bitmask(s)}"
    when 7 then "#{pick(*%w[and orr eor ands bic orn eon bics])} #{r.()}, #{r.()}, #{r.()}#{pick("", ", #{pick("lsl", "lsr", "asr", "ror")} #{imm(0...n)}")}"
    when 8 then pick("#{pick("cmp", "cmn")} #{s}#{num}, #{imm(-4095..4095)}", "#{pick("cmp", "cmn", "tst")} #{r.()}, #{r.()}", "tst #{r.()}, #{bitmask(s)}")
    when 9, 10 then v = @r.rand(65536) << (16 * @r.rand(n / 16)); "mov #{s}#{num}, #{pick(bitmask(s), "##{v}", "##{~v}", "##{@r.rand(-70..70)}")}"
    when 11 then "mov#{pick("z", "n", "k")} #{r.()}, #{imm(0..65535)}#{pick("", ", lsl #{hash}#{16 * @r.rand(n / 16)}")}"
    when 12 then "#{pick(*%w[lsl lsr asr ror])} #{r.()}, #{r.()}, #{pick(r.(), imm(0...n))}"
    when 13 then l = @r.rand(n); "#{pick(*%w[ubfx sbfx bfxil ubfiz sbfiz bfi])} #{r.()}, #{r.()}, ##{l}, ##{@r.rand(1..n - l)}"
    when 14 then pick("#{pick("madd", "msub")} #{r.()}, #{r.()}, #{r.()}, #{r.()}", "#{pick(*%w[mul mneg udiv sdiv adc sbcs])} #{r.()}, #{r.()}, #{r.()}", "#{pick("smull", "umull")} #{reg("x")}, #{reg("w")}, #{reg("w")}", "#{pick("smulh", "umulh")} #{reg("x")}, #{reg("x")}, #{reg("x")}", "#{pick("smaddl", "umaddl", "smsubl", "umsubl")} #{reg("x")}, #{reg("w")}, #{reg("w")}, #{reg("x")}")
    when 15 then pick("#{pick("cset", "csetm")} #{r.()}, #{cc}", "#{pick(*%w[csel csinc csinv csneg])} #{r.()}, #{r.()}, #{r.()}, #{cc}", "#{pick("cinc", "cinv", "cneg")} #{r.()}, #{r.()}, #{cc}", "#{pick("ccmp", "ccmn")} #{r.()}, #{pick(r.(), imm(0..31))}, #{imm(0..15)}, #{cc}")
    when 16 then "#{pick(*%w[neg negs mvn mov rbit rev16 clz cls rev])} #{r.()}, #{r.()}"
    when 17 then pick("#{pick("sxtb", "sxth")} #{r.()}, #{reg("w")}", "sxtw #{reg("x")}, #{reg("w")}", "#{pick("uxtb", "uxth")} #{reg("w")}, #{reg("w")}", "extr #{r.()}, #{r.()}, #{r.()}, #{imm(0...n)}")
    when 18 then address
    else pick("nop", "hint #34", "brk #1000", "dmb ish", "dmb ishst", "dsb sy", "isb", "svc #0", "mrs #{reg("x")}, #{pick(*%w[cntvct_el0 fpcr nzcv])}", "msr fpsr, #{reg("x")}", "ret", "blr x#{num}", "br x#{num}", "yield")
    end
  end

  def vector
    s = pick("s", "d")
    f = -> { freg(s) }
    gen = s == "s" ? "w" : "x"
    case @r.rand(15)
    when 0, 1 then "#{pick(*%w[fmul fdiv fadd fsub fmax fmin fmaxnm fminnm fnmul])} #{f.()}, #{f.()}, #{f.()}"
    when 2 then "#{pick(*%w[fmov fabs fneg fsqrt frintn frintp frintm frintz frinta frintx frinti])} #{f.()}, #{f.()}"
    when 3 then "#{pick("fcmp", "fcmpe")} #{f.()}, #{pick(f.(), "#0.0")}"
    when 4 then pick("fmov #{f.()}, #{reg(gen)}", "fmov #{reg(gen)}, #{f.()}", "fmov #{f.()}, ##{pick("", "-")}#{pick("1.0", "0.5", "2.0", "31.0", "0.125", "1.9375")}")
    when 5 then a, b = pick(%w[s d], %w[d s], %w[h s], %w[d h]); "fcvt #{freg(a)}, #{freg(b)}"
    when 6 then "fcvt#{pick(*%w[zs zu ns nu as au ps pu ms mu])} #{reg(size)}, #{f.()}"
    when 7 then "#{pick("scvtf", "ucvtf")} #{f.()}, #{pick(reg(size), f.())}"
    when 8 then pick("fcsel #{f.()}, #{f.()}, #{f.()}, #{cc}", "#{pick(*%w[fmadd fmsub fnmadd fnmsub])} #{f.()}, #{f.()}, #{f.()}, #{f.()}")
    when 9, 10 then ops, arr = pick(*SAME3.to_a); a = pick(*arr); "#{pick(*ops)} #{vec(a)}, #{vec(a)}, #{vec(a)}"
    when 11 then a = pick("2s", "4s", "2d"); "#{pick(*%w[fneg fabs fsqrt scvtf ucvtf fcvtzs fcvtzu])} #{vec(a)}, #{vec(a)}"
    when 12
      w, h, f2 = pick(%w[8h 8b 16b], %w[4s 4h 8h], %w[2d 2s 4s])
      pick("#{pick("sxtl", "uxtl")} #{vec(w)}, #{vec(h)}", "#{pick("sxtl2", "uxtl2")} #{vec(w)}, #{vec(f2)}", "xtn #{vec(h)}, #{vec(w)}", "xtn2 #{vec(f2)}, #{vec(w)}")
    when 13 then a = pick(*ARR); n = { "b" => 8, "h" => 16, "s" => 32, "d" => 64 }[a[-1]]; pick("#{pick("ushr", "sshr")} #{vec(a)}, #{vec(a)}, #{imm(1..n)}", "shl #{vec(a)}, #{vec(a)}, #{imm(0...n)}")
    else
      a, g = pick(%w[4s w], %w[2d x])
      l = "#{a[-1]}[#{@r.rand(a.to_i)}]"
      pick("dup #{vec(a)}, #{pick(reg(g), vec(l))}", "mov #{reg(g)}, #{vec(l)}", "mov #{freg(a[-1])}, #{vec(l)}", "mov #{vec(l)}, #{reg(g)}", "mov #{vec("16b")}, #{vec("16b")}", "umov #{reg("w")}, #{vec("b[#{@r.rand(16)}]")}", "smov #{reg("x")}, #{vec("h[#{@r.rand(8)}]")}")
    end
  end

  def insn = pick(-> { vector }, -> { memory }, -> { integer }, -> { integer }).call

  def branch(labels)
    t = pick(*labels)
    t = pick("ext", "glob", "wk", "ext+4", "loc_fn") if @r.rand(5).zero?
    pick("b#{pick("", ".")}#{cc} #{t}", "b#{cc} #{t}", "b #{t}", "bl #{t}", "cb#{pick("", "n")}z #{reg(size)}, #{t}", "adr #{reg("x")}, #{t}")
  end

  def data(labels) = pick(super, ".word #{@r.rand(1 << 32)}", ".xword #{sym}", ".hword 7")
  # (LEB128 in code is refused; what follows it must be aligned)
  def code_data(labels) = pick(".word #{@r.rand(1 << 32)}", ".quad #{sym}", ".word #{pick(*labels)}-#{labels[0]}", ".inst 0xd503201f", ".word #{sym}-.", ".ascii \"abcd\"")
  def skip = ".zero #{4 * @r.rand(1..40)}"
  def padding = "\t#{pick(".p2align #{pick(2, 3, 4, 5, 6)}#{pick("", "", ",,8", ",,12")}", ".align #{pick(2, 3, 4)}", ".balign 16")}"
  def prologue = ["\tstp x29, x30, [sp, -32]!", "\t.cfi_def_cfa_offset 32", "\t.cfi_offset 29, -32", "\t.cfi_offset x30, -24", "\tmov x29, sp", "\t.cfi_def_cfa_register x29"]
  def cfi_insn = pick("\t.cfi_offset x19, -16", "\t.cfi_offset d#{@r.rand(8..15)}, -#{8 * @r.rand(3..40)}", "\t.cfi_def_cfa sp, 16", "\t.cfi_adjust_cfa_offset 16", "\t.cfi_restore x19", "\t.cfi_offset q8, -48")
  def lcom_use = "\tadrp x0, lcom"
  def tls_use = ["\tadd x0, x0, #:tprel_hi12:tb+4, lsl #12", "\tadd x0, x0, #:tprel_lo12_nc:tb+4", "\tadrp x1, :gottprel:tv", "\tldr x1, [x1, #:gottprel_lo12:tv]"]
end

# The forms of riscv64.cpp. No line tables: they are refused.
class Riscv64Gen < Gen
  X = %w[zero ra sp gp tp fp x5 x18 x31] + (0..7).map { |i| "a#{i}" } + (0..6).map { |i| "t#{i}" } + (0..11).map { |i| "s#{i}" }
  F = (0..11).flat_map { |i| ["ft#{i}", "fs#{i}"] } + (0..7).map { |i| "fa#{i}" } + %w[f0 f31]
  RM = ["", "", "", ", rtz", ", rne", ", rdn", ", rup", ", rmm", ", dyn"].freeze

  def reg(_ = nil) = pick(*X)
  def dest = pick(*X.drop(1))
  def freg = pick(*F)
  def at = "#{sym}#{pick("", "", "+#{@r.rand(1..5000)}", "-#{@r.rand(1..9)}")}"
  def small = pick(0, 1, -1, 2047, -2048, @r.rand(-2048..2047), "0x#{@r.rand(2048).to_s(16)}")
  def wide = [@r.rand(1 << @r.rand(1..64)) * pick(1, 1, -1), (1 << @r.rand(64)) - pick(0, 1, 2048, 2049), @r.rand(1 << 20) << @r.rand(44)].sample(random: @r).then { |v| v < -(1 << 63) ? 0 : v }
  def mem = pick("#{small}(#{reg})", "#{small}(#{reg})", "(#{reg})", "%lo(#{at})(#{reg})", "%tprel_lo(ext_tls#{pick("", "+8")})(#{reg})")

  # what has a compressed form, or nearly
  def compressible
    c = -> { pick(*%w[s0 s1 a0 a1 a2 a3 a4 a5]) }
    d = pick(c.(), c.(), reg)
    i = pick(0, 1, -1, 31, 32, -32, -33, 16, 48, -512, 496, 512, 1020, 1024, @r.rand(-40..40), 4 * @r.rand(130), 16 * @r.rand(-33..33))
    case @r.rand(9)
    when 0 then "#{pick(*%w[add sub xor or and addw subw])} #{d}, #{pick(d, d, c.(), "zero")}, #{pick(d, c.(), c.(), reg, "zero")}"
    when 1 then "#{pick(*%w[addi addiw andi add and])} #{d}, #{pick(d, d, "sp", "zero", c.())}, #{i}"
    when 2 then "addi sp, sp, #{i}"
    when 3 then "#{pick(*%w[slli srli srai])} #{d}, #{pick(d, d, c.())}, #{@r.rand(64)}"
    when 4, 5 then "#{pick(*%w[lw ld sw sd])} #{d}, #{pick(8, 4) * @r.rand(-1..70)}(#{pick("sp", c.())})"
    when 6 then "#{pick(*%w[fld fsd flw fsw])} #{pick("fs0", "fa1", "fa5", freg)}, #{pick(8, 8, 4) * @r.rand(-1..70)}(#{pick("sp", c.())})"
    when 7 then pick("li #{d}, #{i}", "lui #{d}, #{pick(0, 1, 31, 32, 0xfffff, 0xfffe0, 0xfffdf)}", "li #{d}, #{i * 4096}")
    else pick("mv #{d}, #{pick(reg, "zero")}", "sext.w #{d}, #{pick(d, reg)}", "zext.w #{d}, #{d}", "jr #{d}", "jalr #{d}", "jalr zero, #{d}", "jalr ra, #{d}, 0", "nop", "not #{d}, #{d}", "neg #{d}, #{d}")
    end
  end

  def insn
    return compressible if @r.rand(3).zero?

    case @r.rand(24)
    when 0..3 then "#{pick(*%w[add sub sll slt sltu xor srl sra or and addw subw sllw srlw sraw mul mulh mulhu mulhsu div divu rem remu mulw divw divuw remw remuw])} #{reg}, #{reg}, #{reg}"
    when 4, 5 then "#{pick(*%w[addi slti sltiu xori ori andi addiw add slt sltu xor or and addw])} #{reg}, #{reg}, #{small}"
    when 6 then "#{pick(*%w[slli srli srai sll srl sra])} #{reg}, #{reg}, #{@r.rand(64)}"
    when 7 then "#{pick(*%w[slliw srliw sraiw sllw srlw sraw])} #{reg}, #{reg}, #{@r.rand(32)}"
    when 8, 9 then "#{pick(*%w[lb lh lw ld lbu lhu lwu sb sh sw sd])} #{reg}, #{mem}"
    when 10 then "#{pick(*%w[flw fld fsw fsd])} #{freg}, #{mem}"
    when 11 then pick("#{pick(*%w[lb lh lw ld lbu lhu lwu])} #{dest}, #{at}", "#{pick(*%w[sb sh sw sd])} #{reg}, #{at}, t0", "#{pick(*%w[flw fld fsw fsd])} #{freg}, #{at}, t1")
    when 12, 13 then "li #{reg}, #{wide}"
    when 14 then pick("lui #{reg}, #{@r.rand(1 << 20)}", "auipc #{reg}, #{@r.rand(1 << 20)}", "lui #{reg}, %hi(#{at})", "addi #{reg}, #{reg}, %lo(#{at})", "lui #{reg}, %tprel_hi(ext_tls)#{pick("", "+3")}", "add #{reg}, #{reg}, tp, %tprel_add(ext_tls)", "addi #{reg}, #{reg}, %tprel_lo(ext_tls)+3")
    when 15 then "#{pick("lla", "lla", "lga")} #{dest}, #{at}".sub(/\Alga (\w+), .*/, 'lga \1, ext')
    when 16 then "#{pick(*%w[mv not neg negw sext.b sext.h sext.w zext.b zext.h zext.w seqz snez sltz sgtz])} #{reg}, #{reg}"
    when 17 then pick("jr #{reg}", "jalr #{reg}", "jalr #{reg}, #{reg}", "jalr #{reg}, #{reg}, #{small}", "jalr #{reg}, #{small}(#{reg})", "ret", "ebreak", "ecall", "nop", "fence", "fence #{pick("rw", "r", "iorw")}, #{pick("w", "rw", "o")}", "fence.i", "fence.tso", "sgt#{pick("", "u")} #{reg}, #{reg}, #{reg}")
    when 18 then pick("csrr #{reg}, #{pick("fcsr", "cycle", "0x300")}", "csrw frm, #{reg}", "csrrs #{reg}, fflags, #{reg}", "csrrwi #{reg}, 3, #{@r.rand(32)}", "rdcycle #{reg}", "rdtime #{reg}", "frcsr #{reg}")
    when 19
      o = pick("", ".aq", ".rl", ".aqrl")
      s = pick("w", "d")
      pick("lr.#{s}#{o} #{reg}, (#{reg})", "sc.#{s}#{o} #{reg}, #{reg}, (#{reg})", "amo#{pick(*%w[swap add xor and or min max minu maxu])}.#{s}#{o} #{reg}, #{reg}, #{pick("", "0")}(#{reg})")
    else float
    end
  end

  def float
    k = pick("s", "d")
    f = -> { freg }
    i = pick("w", "wu", "l", "lu")
    case @r.rand(9)
    when 0, 1 then "#{pick(*%w[fadd fsub fmul fdiv])}.#{k} #{f.()}, #{f.()}, #{f.()}#{pick(*RM)}"
    when 2 then "#{pick(*%w[fsgnj fsgnjn fsgnjx fmin fmax])}.#{k} #{f.()}, #{f.()}, #{f.()}"
    when 3 then "#{pick(*%w[fmadd fmsub fnmadd fnmsub])}.#{k} #{f.()}, #{f.()}, #{f.()}, #{f.()}#{pick(*RM)}"
    when 4 then "#{pick(*%w[fmv fneg fabs])}.#{k} #{f.()}, #{f.()}"
    when 5 then "#{pick(*%w[feq flt fle fgt fge])}.#{k} #{reg}, #{f.()}, #{f.()}"
    when 6 then "fcvt.#{i}.#{k} #{reg}, #{f.()}#{pick(*RM)}"
    when 7 then "fcvt.#{k}.#{i} #{f.()}, #{reg}#{k == "d" && i.start_with?("w") ? "" : pick(*RM)}"
    else pick("fsqrt.#{k} #{f.()}, #{f.()}#{pick(*RM)}", "fcvt.s.d #{f.()}, #{f.()}#{pick(*RM)}", "fcvt.d.s #{f.()}, #{f.()}", "fclass.#{k} #{reg}, #{f.()}", "fmv.x.w #{reg}, #{f.()}", "fmv.x.d #{reg}, #{f.()}", "fmv.w.x #{f.()}, #{reg}", "fmv.d.x #{f.()}, #{reg}")
    end
  end

  def branch(labels)
    t = pick(*labels)
    t = pick("ext", "glob", "wk", "ext+4", "loc", "f1") if @r.rand(6).zero?
    pick("#{pick(*%w[beq bne blt bge bltu bgeu bgt ble bgtu bleu])} #{reg}, #{reg}, #{t}", "#{pick(*%w[beqz bnez bltz bgez bgtz blez])} #{reg}, #{t}", "j #{t}", "jal #{t}", "#{pick("call", "tail")} #{pick(t, sym, "ext@plt")}")
  end

  def data(labels) = super.gsub(/\.sleb128.*/, ".dword 5").gsub(/\.(?=short|long)/, ".")
  def code_data(labels) = pick(".word #{@r.rand(1 << 32)}", ".quad #{sym}", ".word #{pick(*labels)}-#{pick(*labels)}", ".half 1, 2", ".word #{sym}-.", ".ascii \"abcd\"", ".dword #{pick(*labels)}-#{labels[0]}")
  def skip = ".zero #{4 * pick(@r.rand(1..40), @r.rand(400..1100))}"
  def padding = "\t#{pick(".p2align #{pick(2, 3, 4, 5, 6)}#{pick("", "", ",,8", ",,12")}", ".align #{pick(2, 3, 4)}", ".balign 16")}"
  def prologue = ["\tadd sp, sp, -16", "\t.cfi_def_cfa_offset 16", "\tsd ra, 8(sp)", "\t.cfi_offset ra, -8"]
  def cfi_insn = pick("\t.cfi_offset s1, -16", "\t.cfi_offset fs#{@r.rand(0..11)}, -#{8 * @r.rand(3..40)}", "\t.cfi_offset 9, -20", "\t.cfi_def_cfa s0, 0", "\t.cfi_adjust_cfa_offset 16", "\t.cfi_restore x9", "\t.cfi_def_cfa_register sp", "\t.cfi_escape 0x2e, 0x10")
  def lcom_use = "\tlla a0, lcom"
  def tls_use = ["\tlui a0, %tprel_hi(tb)", "\tadd a0, a0, tp, %tprel_add(tb+4)", "\taddi a0, a0, %tprel_lo(tb+4)", "\tla.tls.ie #{reg}, tv"]
  def file = super.lines.grep_v(/\A\t\.(loc |file )/).join
end

if $PROGRAM_NAME == __FILE__
  arch = ARGV.grep(/\A--arch=/).last
  gen = { nil => Gen, "--arch=x86_64" => Gen, "--arch=i386" => I386Gen, "--arch=arm64" => Arm64Gen, "--arch=riscv64" => Riscv64Gen }[arch] or abort "qbe-as-fuzz: #{arch}?"
  dir, count, seed = ARGV.reject { |a| a.start_with?("--arch=") }
  abort "usage: qbe-as-fuzz.rb [--arch=x86_64|i386|arm64|riscv64] DIR [COUNT] [SEED]" unless dir
  FileUtils.mkdir_p(dir)
  seed = (seed || 1).to_i
  (count || 200).to_i.times { |i| File.write(File.join(dir, format("f%05d.s", i)), gen.new(seed * 1_000_003 + i).file) }
end
