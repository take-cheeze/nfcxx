#!/usr/bin/env ruby
# frozen_string_literal: true

# csky-elf-gcc (CSKY_CC) as the C compiler and linker of tests/pathb-cg/cross.sh csky and csky_fpu: a static program for qemu's user mode,
# with newlib on Linux's system calls (3rd/qbe/tools/csky). The tests' C is written for a `long` of 8 bytes, as the IL's l is: here it is
# a long long.
#   csky-cc.rb [-O1 ...] -o OUT FILE.c FILE.s ... [-lm]
require "shellwords"
require "tmpdir"
require_relative "llp64"

here = File.join(__dir__, "../../3rd/qbe/tools/csky")
args = ARGV.reject { |a| a == "-lstdc++" }
Dir.mktmpdir do |dir|
  args.map!.with_index do |a, k|
    next a unless a.end_with?(".c")

    File.join(dir, "f#{k}.c").tap { |f| File.write(f, llp64(File.read(a))) }
  end
  exit system(*Shellwords.split(ENV["CSKY_CC"] || "csky-elf-gcc"), "-mcpu=ck803", "-fsigned-char", "-fno-builtin", "-nostartfiles", "-Wl,-Ttext-segment=0x10000",
              "-Wl,--no-warn-rwx-segments", "-Wl,--gc-sections", *args, "#{here}/start.S", "#{here}/sys.c", "-lm") || 1
end
