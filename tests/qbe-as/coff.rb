#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Random sources for Windows x64, for qbe-as-check.rb --arch=mingw64: tests/qbe-as/coff.rb DIR COUNT SEED
require "fileutils"
dir, count, seed = ARGV
srand(seed.to_i)
FileUtils.mkdir_p(dir)
count.to_i.times do |k|
  syms = %w[f0 f1 f2 v0 v1 v2 .Ltmp Lx ext ext2 com bss1]
  sym = -> { syms.sample }
  defined = {}
  s = +"\t.file\t\"#{["a.c", "dir/b.cpp"].sample}\"\n"
  n = 0
  define = ->(x) { defined[x] ? "" : "#{defined[x] = x}:\n" }
  data = lambda do
    case rand(8)
    when 0 then "\t.quad #{sym.()}#{["", "+8", "-3"].sample}\n"
    when 1 then "\t.long #{sym.()}#{["", "+8"].sample}\n"
    when 2 then "\t.ascii \"#{"ab" * rand(9)}\\0\"\n"
    when 3 then "\t.long #{sym.()}-.\n"
    when 4 then "\t.balign #{1 << rand(6)}\n"
    when 5 then "\t.rva #{sym.()}\n\t.secrel32 #{sym.()}+4\n"
    when 6 then "\t.byte #{rand(256)}, #{rand(256)}\n"
    else define.(%w[v0 v1 v2 .Ltmp Lx].sample)
    end
  end
  code = lambda do
    case rand(12)
    when 0, 1 then "\tcall #{sym.()}#{["", "", "+4"].sample}\n"
    when 2 then "\tjmp #{sym.()}\n"
    when 3 then "\tjne #{sym.()}\n"
    when 4 then "\tleaq #{sym.()}#{["", "+5"].sample}(%rip), %rax\n"
    when 5 then "\tmovl $#{rand(300)}, #{sym.()}(%rip)\n"
    when 6 then "\tmovabsq $#{sym.()}, %rcx\n\tmovq $#{sym.()}+1, %rdx\n\tmovl $#{sym.()}, %edx\n"
    when 7 then "#{n += 1}0:\n#{"\tnop\n" * rand(60)}#{"\tmovl $1, 8(%rsp)\n" * rand(20)}\tjg #{n}0b\n\tjl 77f\n#{"\tpause\n" * rand(70)}77:\n"
    when 8 then "\t.p2align #{rand(6)}#{",,#{rand(1..16)}" if rand < 0.4}\n"
    when 9 then "\t.byte #{rand(256)}\n"
    when 10 then define.([".Ltmp", "Lx"].sample)
    else "\taddsd #{sym.()}(%rip), %xmm1\n\trex.W jmp *#{sym.()}(%rip)\n"
    end
  end
  function = lambda do |f|
    r = "#{"\t.globl\t#{f}\n" if rand < 0.7}\t.def\t#{f};\t.scl\t#{rand(2..3)};\t.type\t32;\t.endef\n\t.seh_proc\t#{f}\n#{f}:\n"
    rand(4).times { r << "\tpushq %r12\n\t.seh_pushreg\t%r1#{rand(2..5)}\n" }
    r << "\tsubq $1, %rsp\n\t.seh_stackalloc\t#{[8, 40, 128, 136, 4096, 524_280, 524_288, 1_000_000].sample}\n" if rand < 0.7
    r << "\tleaq 32(%rsp), %rbp\n\t.seh_setframe\t%rbp, #{16 * rand(16)}\n" if rand < 0.5
    rand(3).times { r << "\tmovaps %xmm6, (%rsp)\n\t.seh_savexmm\t%xmm#{rand(6..15)}, #{[0, 16, 4096, 1_048_560, 1_048_576, 24].sample}\n" }
    r << "\tmovq %rbx, (%rsp)\n\t.seh_savereg\t%rbx, #{[8, 524_280, 524_288, 12].sample}\n" if rand < 0.4
    r << "\t.seh_endprologue\n" if rand < 0.95
    rand(1..8).times { r << code.() }
    if rand < 0.3
      r << "\t.seh_handler\t#{sym.()}, @#{%w[unwind except].sample}#{", @except" if rand < 0.5}\n\t.seh_handlerdata\n"
      rand(5).times { r << data.() }
      r << "\t.uleb128 77f-76f\n76:#{"\t.byte 1\n" * rand(150)}77:\n" if rand < 0.5
      r << ["\t.text\n", "\t.seh_code\n"].last
    end
    r << "\tret\n\t.seh_endproc\n"
    defined[f] = f
    r
  end
  funcs = %w[f0 f1 f2]
  rand(2..7).times do
    case rand(8)
    when 0, 1 then (f = funcs.shift) && s << "\t.text\n" << function.(f)
    when 2 then (f = funcs.shift) && s << "\t.section\t.text$#{f},\"x\"\n\t.linkonce #{%w[discard same_size one_only same_contents].sample}\n" << function.(f)
    when 3 then s << "\t#{[".data", ".section .rdata,\"dr\"", ".section .ctors,\"w\"", ".section .data$q,\"w\"", ".section mine_is_long,\"dr\"", ".section .rodata"].sample}\n" << Array.new(rand(1..6)) { data.() }.join
    when 4 then s << "\t.bss\n\t.align #{1 << rand(6)}\n" << (defined["bss1"] ? "" : define.("bss1")) << "\t.space #{rand(50)}\n"
    when 5 then defined["com"] || (s << "\t.comm com, #{rand(1..90)}#{", #{rand(6)}" if rand < 0.7}\n"; defined["com"] = 1)
    when 6 then defined["v2"] || (s << "\t.lcomm v2,#{rand(1..40)}#{",#{1 << rand(6)}" if rand < 0.6}\n"; defined["v2"] = 1)
    else s << "\t.ident\t\"x#{rand(9)}\"\n"
    end
  end
  (%w[.Ltmp Lx] - defined.keys).each { |x| s << "\t.data\n#{x}:\t.byte 1\n" }
  File.write("#{dir}/#{k}.s", s)
end
