#!/usr/bin/env ruby
# frozen_string_literal: true

# riscv32-none-elf-gcc (RV32_CC) as the C compiler and linker of tests/pathb-cg/cross.sh rv32 and rv32i: a static program for qemu's
# user mode with newlib, whose system calls are Linux's numbers. RV32_ARCH: rv32im, rv32i, rv32imafc or rv32imafdc; RV32_ABI: ilp32, ilp32f or ilp32d. The tests' C is written for a `long` of
# 8 bytes, as the IL's l is: here it is a long long.
#   rv32-cc.rb [-O1 ...] -o OUT FILE.c FILE.s ... [-lm]
require "shellwords"
require "tmpdir"
require_relative "llp64"

args = ARGV.reject { |a| a == "-lstdc++" }
Dir.mktmpdir do |dir|
  args.map!.with_index do |a, k|
    next a unless a.end_with?(".c")

    File.join(dir, "f#{k}.c").tap { |f| File.write(f, llp64(File.read(a))) }
  end
  exit system(*Shellwords.split(ENV["RV32_CC"] || "riscv32-none-elf-gcc"), "-march=#{ENV["RV32_ARCH"] || "rv32im"}", "-mabi=#{ENV["RV32_ABI"] || "ilp32"}",
              "-mstrict-align", "-I#{File.join(__dir__, "../il/i386")}", "-fsigned-char", "-fno-builtin", "-static", *args, File.join(__dir__, "../il/tools/csky/rt.c"), File.join(__dir__, "rv32-tp.c"), "-lm") || 1
end
