#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Random CK803 sources for scripts/csky-as-check.rb: every instruction form, and functions that stress literal pool
# placement, branch relaxation and unwind tables. Usage: scripts/csky-as-fuzz.rb DIR [COUNT] [SEED]
require "fileutils"

class Gen
  def initialize(seed, cpu)
    @r = Random.new(seed)
    @cpu = cpu
    @dsp = cpu.end_with?("803e", "803ef")
    @fpu = cpu.end_with?("803f", "803ef")
  end

  def flags
    abi = @fpu ? pick("", "", " -mfloat-abi=soft", " -mfloat-abi=softfp", " -mfloat-abi=hard", " -mhard-float") : ""
    "# csky-as-flags: -mcpu=#{@cpu}#{abi}\n"
  end

  def freg = "#{pick("vr", "fr")}#{@r.rand(16)}"
  def gpr = "r#{@r.rand(32)}"

  def dsp
    case @r.rand(4)
    when 0 then "#{pick(*%w[mulu mulua mulus muls mulsa mulss mulsha mulshs mulswa mulsws vmulsh vmulsha vmulshs vmulsw vmulswa vmulsws])} #{gpr}, #{gpr}"
    when 1 then "#{pick("mfhi", "mflo", "mfhis", "mflos", "mthi", "mtlo")} #{gpr}"
    when 2 then pick("mulsw #{gpr}, #{gpr}, #{gpr}", "mulsw #{gpr}, #{gpr}")
    else "mvtc"
    end
  end

  def fpu
    case @r.rand(12)
    when 0 then "#{pick(*%w[fadds fsubs fmuls fnmuls fmacs fmscs fnmacs fnmscs fdivs])} #{freg}, #{freg}, #{freg}"
    when 1 then "#{pick(*%w[fmovs fabss fnegs frecips fsqrts fsitos fuitos])} #{freg}, #{freg}"
    when 2 then "#{pick("fstosi", "fstoui")}.#{pick("rn", "rz", "rpi", "rni")} #{freg}, #{freg}"
    when 3 then pick("fcmpzhss #{freg}", "fcmpzlss #{freg}", "fcmpznes #{freg}", "fcmpzuos #{freg}", "fcmphss #{freg}, #{freg}", "fcmplts #{freg}, #{freg}", "fcmpnes #{freg}, #{freg}", "fcmpuos #{freg}, #{freg}")
    when 4 then pick("fmfvrl #{gpr}, #{freg}", "fmtvrl #{freg}, #{gpr}")
    when 5 then "#{pick("flds", "fsts")} #{freg}, (#{gpr}#{pick("", ", #{imm(0, 255) * 4}")})"
    when 6 then "#{pick("fldrs", "fstrs")} #{freg}, (#{gpr}, #{gpr} << #{imm(0, 3)})"
    when 7
      a = @r.rand(0..14)
      "#{pick("fldms", "fstms")} vr#{a}-vr#{@r.rand(a..15)}, (#{gpr})"
    when 8 then "fmovis #{freg}, #{pick("", "-")}#{(256 + @r.rand(256)) * 2.0**-(8 + pick(-3, -1, 0, 1, 4)) }"
    when 9, 10 then "flrws #{freg}, #{pick("1", "1.5", "-2.25", "3.14159", "1e10", "0.1", "#{@r.rand(1000)}.#{@r.rand(1000)}")}"
    else pick("mtcr #{gpr}, cr<#{pick(1, 2)}, 2>", "mfcr #{gpr}, cr<#{pick(0, 1, 2)}, 2>", "mfcr #{gpr}, #{pick("fid", "fcr", "fesr")}")
    end
  end

  def pick(*a) = a[@r.rand(a.size)]
  def reg(max = 31) = "r#{@r.rand(3).zero? ? @r.rand(max + 1) : @r.rand([8, max + 1].min)}"
  def low = "r#{@r.rand(8)}"

  def imm(lo, hi)
    pick(lo, hi, lo + 1, hi - 1, @r.rand(lo..hi), @r.rand(lo..[hi, lo + 40].min)).clamp(lo, hi)
  end

  def same_or(a, max = 31) = @r.rand(2).zero? ? a : reg(max)

  def instruction
    return dsp if @dsp && @r.rand(5).zero?
    return fpu if @fpu && @r.rand(4).zero?

    z = reg
    x = same_or(z)
    y = same_or(z)
    case @r.rand(34)
    when 0 then "#{pick(*%w[addu add subu sub addc and andn or xor nor lsl lsr asr rotl mult mulsh subc])} #{z}, #{x}, #{y}"
    when 1 then "#{pick(*%w[addu subu addc subc and andn or xor nor lsl lsr asr rotl mult mulsh])} #{z}, #{y}"
    when 2 then "#{pick(*%w[cmphs cmplt cmpne tst cmpls cmpgt mov])} #{z}, #{x}"
    when 3 then "#{pick(*%w[zextb zexth sextb sexth revb revh])} #{z}, #{x}"
    when 4 then pick("zextb #{z}", "not #{z}", "not #{z}, #{x}", "mvc #{z}", "mvcv #{z}", "clrf #{z}", "clrt #{z}", "tstnbz #{z}", "tstlt #{z}", "tstle #{z}", "tstne #{z}")
    when 5 then "#{pick("cmphsi", "cmplti")} #{z}, #{pick(imm(1, 32), imm(1, 65536))}"
    when 6 then "#{pick("cmpnei", "cmplei")} #{z}, #{pick(imm(0, 31), imm(0, 65535))}"
    when 7 then pick("movi #{z}, #{pick(imm(0, 255), imm(0, 65535))}", "movih #{z}, #{imm(0, 65535)}", "bmaski #{z}, #{imm(1, 32)}", "bgeni #{z}, #{imm(0, 31)}")
    when 8 then "addi #{z}, #{pick(imm(1, 8), imm(1, 256), imm(1, 4096))}"
    when 9 then "subi #{z == "r14" ? "r3" : z}, #{pick(imm(1, 8), imm(1, 256), imm(1, 4096))}"
    when 10 then "addi #{z}, #{x}, #{pick(imm(1, 8), imm(1, 256), imm(1, 4096))}"
    when 11 then "subi #{z}, #{x}, #{pick(imm(1, 8), imm(1, 256), imm(1, 4096))}"
    when 12 then pick("addi #{z}, sp, #{imm(1, 255) * 4}", "addi sp, sp, #{pick(imm(0, 127) * 4, imm(1, 1024) * 4)}", "subi sp, sp, #{pick(imm(0, 127) * 4, imm(1, 1024) * 4)}", "addi #{z}, r28, #{imm(1, 0x40000)}", "addi sp, #{imm(1, 127) * 4}", "subi sp, #{imm(1, 127) * 4}")
    when 13 then "#{pick("lsli", "lsri", "asri", "rotli")} #{z}, #{x}, #{imm(0, 31)}"
    when 14 then "#{pick("lsli", "lsri", "rotli")} #{z}, #{imm(0, 31)}"
    when 15 then pick("lslc #{z}, #{x}, #{imm(1, 32)}", "lsrc #{z}, #{x}, #{imm(1, 32)}", "asrc #{z}, #{x}, #{imm(1, 32)}", "xsr #{z}, #{x}, #{imm(1, 32)}", "rotri #{z}, #{x}, #{imm(1, 31)}", "asrc #{z}", "lslc #{z}", "lsrc #{z}", "xsr #{z}")
    when 16 then "#{pick("bclri", "bseti")} #{z}, #{pick("#{x}, ", "")}#{imm(0, 31)}"
    when 17 then "btsti #{z}, #{imm(0, 31)}"
    when 18 then pick("andi #{z}, #{x}, #{imm(0, 4095)}", "andi #{z}, #{imm(0, 4095)}", "andni #{z}, #{x}, #{imm(0, 4095)}", "xori #{z}, #{x}, #{imm(0, 4095)}", "ori #{z}, #{x}, #{imm(0, 65535)}")
    when 19
      lsb = imm(0, 31)
      "#{pick("zext", "sext", "ins")} #{z}, #{x}, #{imm(lsb, 31)}, #{lsb}"
    when 20 then pick("#{pick("incf", "inct", "decf", "dect", "decgt", "declt", "decne")} #{z}, #{x}, #{imm(0, 31)}", "#{pick("incf", "inct", "decf", "dect", "decgt", "declt", "decne")} #{z}", "movf #{z}, #{x}", "movt #{z}, #{x}")
    when 21
      w = pick(%w[ld.b 1], %w[ld.h 2], %w[ld.w 4], %w[st.b 1], %w[st.h 2], %w[st.w 4], %w[ld.bs 1], %w[ld.hs 2])
      s = w[1].to_i
      "#{w[0]} #{z}, (#{pick(x, "sp", low)}, #{pick(imm(0, 31), imm(0, 255), imm(0, 4095)) * s})"
    when 22 then "#{pick(*%w[ldr.b ldr.h ldr.w ldr.bs ldr.hs str.b str.h str.w])} #{z}, (#{x}, #{y} << #{imm(0, 3)})"
    when 23
      hi = pick(4, 5, 8, 11, nil)
      list = [hi && "r4#{"-r#{hi}" if hi > 4}", pick("r15", nil), pick("r16-r17", "r16", nil, nil, nil), pick("r28", nil, nil, nil)].compact
      list = ["r15"] if list.empty?
      "#{pick("push", "pop")} #{list.join(", ")}"
    when 24
      a = @r.rand(1..25)
      pick("ldm r#{a}-r#{a + @r.rand(1..5)}, (#{x})", "stm r#{a}-r#{a + @r.rand(1..5)}, (#{x})", "ldq r4-r7, (#{x})", "stq r4-r7, (#{x})")
    when 25 then "#{pick("divs", "divu", "ixh", "ixw")} #{z}, #{pick("#{x}, ", "")}#{y}"
    when 26 then pick("abs #{z}", "abs #{z}, #{x}", "brev #{z}", "brev #{z}, #{x}", "ff0 #{z}, #{x}", "ff1 #{z}, #{x}", "ff1 #{z}", "bgenr #{z}, #{x}", "xtrb0 #{z}, #{x}", "xtrb1 #{z}, #{x}", "xtrb2 #{z}, #{x}", "xtrb3 #{z}, #{x}", "ixd #{z}, #{x}, #{y}", "rsub #{z}, #{x}, #{y}", "rsub #{z}, #{y}")
    when 27 then @dsp || @fpu ? "nop" : pick("mul.u32 #{z}, #{x}, #{y}", "mul.s32 #{z}, #{x}, #{y}", "mula.u32 #{z}, #{x}, #{y}", "mula.s32 #{z}, #{x}, #{y}", "mula.32.l #{z}, #{x}, #{y}", "mulall.s16.s #{z}, #{x}, #{y}")
    when 28 then pick("jmp #{z}", "jsr #{z}", "rts", "bkpt", "nop", "setc", "clrc", "rte", "rfi", "wait", "doze", "stop", "sync", "sync #{imm(0, 31)}", "trap #{imm(0, 3)}", "idly #{imm(0, 32)}", "sce #{imm(0, 15)}", "nie", "nir", "ipush", "ipop", "wsc", "idly4")
    when 29
      cr = pick("psr", "vbr", "epsr", "epc", "ss0", "ss4", "gcr", "gsr", "cr<#{imm(0, 31)}, #{imm(0, 3)}>", "cr<#{imm(0, 31)},0>", "usp".then { "cr<14, 1>" })
      pick("mfcr #{z}, #{cr}", "mtcr #{z}, #{cr}")
    when 30 then "#{pick("psrset", "psrclr")} #{%w[ee ie fe af sie].sample(1 + @r.rand(3), random: @r).join(", ")}"
    when 31 then "lrw #{z}, #{pick(imm(0, 300), imm(0, 65535), imm(0, 65535) << 16, @r.rand(1 << 32), -imm(1, 1000))}"
    when 32 then "#{pick("neg", "rotlc")} #{z}#{", 1" if false}".then { |s| s.start_with?("rotlc") ? "#{s}, 1" : s }
    else "rsubi #{z}, #{imm(0, 4094)}"
    end
  end

  def filler(n)
    Array.new(n) { "\t#{pick("addu r1, r2, r3", "movi r2, 7", "addu r9, r2, r3", "nop", "ld.w r2, (r3, 2000)")}" }
  end

  # a function of blocks with branches between them, pool loads and calls, the distances chosen around the limits
  def function(name, out, syms)
    n = 3 + @r.rand(12)
    labels = Array.new(n) { |i| ".L#{name}_#{i}" }
    out << "\t.section .text.#{name},\"ax\",@progbits"
    out << pick("\t.align 2", "\t.balign 4", "\t.align 1", "\t.p2align 3")
    out << "\t.globl #{name}" if @r.rand(2).zero?
    out << "\t.type #{name}, @function"
    out << "#{name}:"
    cfi = @r.rand(2).zero?
    if cfi
      out << "\t.cfi_startproc"
      out << "\t.cfi_personality 0x9b, DW.ref.p\n\t.cfi_lsda 0x1b, .Lx_#{name}" if @r.rand(3).zero?
      out << "\tpush r4, r15" << "\t.cfi_def_cfa_offset 8" << "\t.cfi_offset 4, -8" << "\t.cfi_offset 15, -4"
    end
    labels.each do |l|
      out << "#{l}:"
      (1 + @r.rand(12)).times do
        if @lines && @r.rand(3).zero?
          out << "\t.loc #{pick(1, 2)} #{imm(1, 900)}#{pick("", " #{imm(0, 80)}")}#{pick("", "", " is_stmt 0", " is_stmt 1", " discriminator #{imm(0, 9)}", " prologue_end", " basic_block", " epilogue_begin", " view .LVU#{@view += 1}")}"
          out << "\t.loc 1 #{imm(1, 9)} view -0" if @r.rand(20).zero?
        end
        t = pick(*labels)
        t = pick(t, "#{name}", "ext_fn", syms.sample(random: @r) || t)
        case @r.rand(16)
        when 0 then out << "\tjbr #{t}"
        when 1 then out << "\t#{pick("jbt", "jbf")} #{t}"
        when 2 then out << "\t#{pick("jbez", "jbnez", "jbhz", "jblsz", "jblz", "jbhsz")} #{reg}, #{t}"
        when 3 then out << "\tjbsr #{pick("ext_fn", name, syms.sample(random: @r) || name)}"
        when 4 then out << "\tlrw #{reg}, #{pick("ext_data", name, labels.sample(random: @r), "#{name}+#{imm(0, 40)}", ".LC#{@r.rand(4)}", "obj+4", "obj")}"
        when 5 then out << "\tlrw #{reg}, #{pick(@r.rand(1 << 32), 0x12345678, 0x10001 + @r.rand(3000))}"
        when 6 then out.concat(filler(pick(1, 40, 120, 250, 500)))
        when 7 then out << "\t.fill #{pick(2, 100, 480, 1000, 1030)}, 1, 0" if @r.rand(3).zero?
        when 8 then out << "\trts" << "\t.long #{pick("1", t)}" if @r.rand(4).zero?
        when 9 then out << pick("\tjmp r15", "\trts", "\tpop r4, r15")
        when 10 then out << pick("\t.align 2", "\t.balign 8", "\t.literals")
        when 11 then out << "\tjmpi #{t}" if @r.rand(4).zero?
        when 12 then out << "\tjsri ext_fn" if @r.rand(2).zero?
        when 13
          out << pick("\t.cfi_remember_state", "\t.cfi_def_cfa_offset #{8 + 4 * @r.rand(100)}", "\t.cfi_offset #{imm(4, 80)}, -#{4 * imm(1, 90)}", "\t.cfi_restore #{imm(4, 80)}") if cfi
        else out << "\t#{instruction}"
        end
        if @r.rand(60).zero?
          out.concat(filler(2))
          out << "\t#{pick("br", "bt", "bf")} #{l}"
          out << "\t#{pick("br32", "bt32", "bf32", "bsr")} #{name}" << "\tbez #{reg}, #{name}"
        end
      end
      out.concat(filler(pick(0, 0, 0, 300, 900))) if @r.rand(12).zero?
    end
    # far targets: beyond 16 bit branches
    out << "\t.literals" << "\t.fill #{pick(33_000, 40_000)}, 2, 0x6c03" << "\tjbr #{labels[0]}" << "\tjbt #{labels[0]}" << "\tjbnez r3, #{labels[0]}" if @r.rand(10).zero?
    out << "\t.cfi_endproc" if cfi
    out << "\t.size #{name}, .-#{name}"
    out << "\t.section .gcc_except_table,\"a\"\n.Lx_#{name}:\n\t.byte 255\n\t.uleb128 .Le_#{name}-.Lb_#{name}\n.Lb_#{name}:"
    labels.each { |l| out << "\t.uleb128 #{l}-#{name}\n\t.sleb128 #{name}-#{l}" }
    out << ".Le_#{name}:"
    syms << name
  end

  def program
    out = ["\t.file \"f.c\"", "\t.text"]
    syms = []
    @view = 0
    @lines = @r.rand(2).zero?
    out << "\t.file 1 \"/tmp/dir/a.c\"\n\t.file 2 \"b.h\"" if @lines
    out << "\t.cfi_sections #{pick(".debug_frame", ".eh_frame, .debug_frame")}" if @r.rand(5).zero?
    (1 + @r.rand(4)).times { |i| function("fn#{i}", out, syms) }
    out << "\t.section .rodata.str1.1,\"aMS\",@progbits,1"
    4.times { |i| out << ".LC#{i}:\n\t.string \"s#{i}\\n\\t\\\"x\\\"\"" }
    out << "\t.data" << "\t.align 2" << "obj:"
    out << "\t.long obj, #{syms.join(", ")}, .LC1, .LC2+1, ext_data-8" << "\t.short 1, -1" << "\t.byte 1, 2, 3"
    out << "\t.4byte obj-." << "\t.uleb128 .Lend-obj, 624485" << "\t.sleb128 obj-.Lend" << ".Lend:"
    out << "\t.zero 3" << "\t.ascii \"a\", \"b\"" << "\t.quad 5, -1" << "\t.base64 \"aGVsbG8=\""
    out << "\t.comm c1,12,8" << "\t.local c2" << "\t.comm c2,6,2" << "\t.weak ext_data" << "\t.set alias, obj" << "\t.weak al2\n\t.set al2, #{syms[0]}"
    out << "\t.section .init_array,\"aw\"\n\t.long #{syms[0]}"
    out << "\t.ident \"fuzz\""
    out << "\t.section .debug_info,\"\"\n\t.4byte .LVU1" << (1..@view).map { |v| "\t.uleb128 .LVU#{v}" }.join("\n") if @lines && @view > 0 && @r.rand(2).zero?
    "#{out.join("\n")}\n"
  end

  def instructions
    "#{Array.new(3000) { "\t#{instruction}" }.join("\n")}\n"
  end
end

dir = ARGV[0] or abort "usage: csky-as-fuzz.rb DIR [COUNT] [SEED]"
count = Integer(ARGV[1] || 200)
seed = Integer(ARGV[2] || 1)
FileUtils.mkdir_p(dir)
count.times do |i|
  g = Gen.new(seed * 100_003 + i, ENV["CSKY_CPU"] || %w[ck803 ck803 ck803e ck803f ck803ef ck803ef][i % 6])
  File.write(File.join(dir, "#{i.even? ? "i" : "f"}#{i}.s"), g.flags + (i.even? ? g.instructions : g.program))
end
