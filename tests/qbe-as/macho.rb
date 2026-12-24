#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Random sources for macOS, for qbe-as-check.rb --arch=macos-ARCH: tests/qbe-as/macho.rb ARCH DIR COUNT SEED
require "fileutils"
arch, dir, count, seed = ARGV
srand(seed.to_i)
arm = arch == "arm64"
FileUtils.mkdir_p(dir)
count.to_i.times do |k|
  labels = %w[_f0 _f1 _f2 _v0 _v1 _v2 Lv Lw l_p Lt0 Lt1 _al .Lv]
  outside = %w[_ext _ext2 _com _weak .Lx]
  defined = {}
  off = -> { ["", "", "", "+8", "+3", "-4", "+100"].sample }
  sym = -> { (rand < 0.3 ? outside : labels).sample }
  seen = -> { rand < 0.3 || defined.empty? ? sym.() : defined.keys.sample }
  s = +""
  s << "\t.subsections_via_symbols\n" if (via = rand < 0.6)
  define = ->(x) { defined[x] ? "" : "#{defined[x] = x}:\n" }
  data = lambda do
    case rand(9)
    when 0, 1 then "\t.quad #{sym.()}#{off.()}\n"
    when 2 then "\t.long #{rand(1 << 31)}\n"
    when 3 then "\t.ascii \"#{"ab;" * rand(5)}\\0\"\n"
    when 4 then "\t.#{%w[long quad].sample} #{(defined.keys - ["_com"]).empty? ? 1 : "#{(defined.keys - ["_com"]).sample}-#{(defined.keys - ["_com"]).sample}"}\n"
    when 5 then "\t.p2align #{rand(5)}\n"
    when 6 then arm && rand < 0.5 ? "\t.p2align 2\nLh#{n = rand(1 << 30)}:\n\t.long _ext@GOT-Lh#{n}\n" : "\t.byte 1, 2\n"
    when 7 then "\t.fill #{rand(20)},1,0\n"
    else define.((%w[_v0 _v1 _v2 Lv Lw l_p .Lv] - defined.keys).sample || "_v0")
    end
  end
  n = 0
  code = lambda do
    case rand(11)
    when 0, 1 then "\t#{arm ? "bl" : "callq"} #{sym.()}#{"+8" if arm && rand < 0.3}\n"
    when 2 then "\t#{arm ? "b" : "jmp"} #{sym.()}\n"
    when 3 then arm ? "\tb.ne #{defined.keys.grep(/\A(_f|Lt)/).sample || "Lt0"}\n" : "\tjne #{sym.()}\n"
    when 4
      if arm
        t = "#{sym.()}@page"
        o = rand < 0.3 ? "+8" : ""
        "\tadrp x0, #{t}#{o}\n\tadd x0, x0, #{t}off#{o}\n\tldr x1, [x0, #{t}off#{o}]\n\tstr w1, [x0, #{t}off]\n"
      else "\tleaq #{sym.()}#{off.()}(%rip), %rax\n"
      end
    when 5
      if arm then "\tadrp x0, _ext@gotpage\n\tldr x0, [x0, _ext@gotpageoff]\n\tadrp x0, _tl@tlvppage\n\tldr x0, [x0, _tl@tlvppageoff]\n"
      else "\tmovq _ext@GOTPCREL(%rip), %rax\n\tcmpq _ext@GOTPCREL(%rip), %r9\n\tmovq _tl@TLVP(%rip), %rdi\n"
      end
    when 6
      if arm then "\tadrp x0, Lfp@page\n\tldr d0, [x0, Lfp@pageoff]\n"
      else "\tmovl $1, #{sym.()}#{off.()}(%rip)\n\tmovb $1, #{sym.()}#{off.()}(%rip)\n\tmovw $1, #{sym.()}(%rip)\n\taddsd Lfp(%rip), %xmm1\n"
      end
    when 7 then "#{n += 1}0:\n#{(arm ? "\tnop\n" : "\tmovl $1, 8(%rsp)\n") * rand(20)}\t#{arm ? "b.gt" : "jg"} #{n}0b\n\t#{arm ? "cbz x1," : "jl"} 77f\n#{"\tnop\n" * rand(70)}77:\n"
    when 8 then "\t.p2align #{arm ? rand(2..5) : rand(6)}#{",,#{rand(1..4) * 4}" if rand < 0.3}\n"
    when 9 then define.(%w[Lt0 Lt1].sample)
    else "\t#{arm ? "mov x1, #{rand(9)} ; a comment" : "xorl %eax, %eax ## a comment"}\n"
    end
  end
  function = lambda do |f|
    r = "#{"\t.globl\t#{f}\n#{"\t.weak_definition #{f}\n" if rand < 0.3}" if rand < 0.7}\t.p2align 2\n#{define.(f)}"
    cfi = rand < 0.7
    body = -> { rand(1..5).times { r << code.() } }
    if cfi
      r << "\t.cfi_startproc\n"
      lsda = rand < 0.3
      r << "\t.cfi_personality 155, #{%w[___gxx_personality_v0 ___other].sample}\n\t.cfi_lsda 16, Lda#{f}\n" if lsda
      body.()
      case arm ? rand(4) : rand(4) + 4
      when 0 then r << "\t.cfi_def_cfa_offset #{[16, 32, 48, 65_520, 65_536].sample}\n"
      when 1
        at = rand(2..6) * 16
        r << "\tstp x29, x30, [sp, -16]!\n\t.cfi_def_cfa #{%w[w29 x29].sample}, #{at}\n\t.cfi_offset w30, -#{at - 8}\n\t.cfi_offset w29, -#{at}\n"
        [[19, 20, "w"], [21, 22, "w"], [23, 24, "w"], [25, 26, "x"], [27, 28, "w"], [8, 9, "b"], [14, 15, "b"]].each do |a, b, c|
          next if rand < 0.5

          a, b = b, a if rand < 0.1
          r << "\t.cfi_offset #{c}#{a}, -#{at + 8}\n\t.cfi_offset #{c}#{b}, -#{at += 16}\n"
        end
      when 2 then r << "\t.cfi_def_cfa x29, 32\n\t.cfi_offset x29, -32\n\t.cfi_offset x30, -24\n\t.cfi_remember_state\n\tnop\n\t.cfi_offset x19, -8\n\t.cfi_restore_state\n"
      when 4 then r << "\tsubq $24, %rsp\n\t.cfi_def_cfa_offset #{[8, 32, 2040].sample}\n"
      when 5, 6
        r << "\tpushq %rbp\n\t.cfi_def_cfa_offset 16\n\t.cfi_offset %rbp, -16\n\tmovq %rsp, %rbp\n\t.cfi_def_cfa_register %#{rand < 0.9 ? "rbp" : "rbx"}\n"
        body.()
        regs = %w[rbx r12 r13 r14 r15].shuffle.take(rand(6))
        regs << "rsi" if rand < 0.1
        regs.each_with_index { |x, k| r << "\t.cfi_offset %#{x}, -#{(regs.size - k) * 8 + 16}\n" }
        r << "\t.cfi_remember_state\n\tnop\n\t.cfi_def_cfa %rsp, 8\n\t.cfi_restore_state\n" if rand < 0.2
      end
      body.()
      r << "\tret\n\t.cfi_endproc\n"
      r << "\t.section __TEXT,__gcc_except_tab\n\t.p2align 2\n#{"GCC_except_table#{f}:\n" if rand < 0.7}Lda#{f}:\n\t.byte 255\n\t.uleb128 Le#{f}-Lda#{f}\nLe#{f}:\n" if lsda
    else
      body.()
      r << "\tret\n"
    end
    r
  end
  funcs = %w[_f0 _f1 _f2]
  rand(2..7).times do
    case rand(8)
    when 0..2 then (f = funcs.shift) && s << "\t.text\n" << function.(f)
    when 3, 4 then s << "\t#{[".data", ".section __DATA,__mine", ".const", ".section __DATA,__thread_vars,thread_local_variables", ".section __DATA,__mod_init_func,mod_init_funcs\n\t.p2align 3"].sample}\n" << Array.new(rand(1..6)) { data.() }.join
    when 5 then defined["_com"] || (s << "\t.comm _com,#{rand(1..90)}#{",#{rand(6)}" if rand < 0.7}\n"; defined["_com"] = 1; outside << "_com")
    when 6
      name = %w[_z0 _z1].sample
      defined[name] || (s << (rand < 0.5 && !arm ? "\t.lcomm #{name},#{rand(1..40)},#{rand(5)}\n" : "\t.zerofill __DATA,#{%w[__bss __common].sample},#{name},#{rand(1..40)},#{rand(5)}\n"); defined[name] = 1; labels << name)
    else s << "\t.globl _al\n\t.set _al, _v0\n" unless defined["_al"] || !(defined["_al"] = 1)
    end
  end
  defined.reject! { |_, v| v == 1 }
  s << "\t.section __TEXT,__literal8,8byte_literals\n\t.p2align 3\nLfp:\t.quad 5\n"
  s << "\t.weak_reference _weak\n" if s.include?("_weak") && rand < 0.8
  s << "\t.data\n" << ((%w[_v0 Lv Lw l_p .Lv] - defined.keys).shuffle.map { |x| "#{x}:\t.quad #{sym.()}\n" }.join)
  s << "\t.text\n" << ((%w[Lt0 Lt1] - defined.keys).map { |x| "#{x}:\t#{arm ? "ret" : "retq"}\n" }.join)
  File.write("#{dir}/#{k}.s", s)
end
