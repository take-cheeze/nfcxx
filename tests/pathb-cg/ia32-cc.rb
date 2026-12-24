#!/usr/bin/env ruby
# frozen_string_literal: true

# gcc -m32 as the C compiler and linker of tests/pathb-cg/cross.sh i386 and i386_regparm3 (REGPARM=1): a static program without a 32-bit C
# library, with ia32/rt.c in its place. The tests' C is written for a `long` of 8 bytes, as the IL's l is: here it is a long long.
#   ia32-cc.rb [-O1 ...] -o OUT FILE.c FILE.s ... [-lstdc++]
require "tmpdir"
require_relative "llp64"

here = File.join(__dir__, "ia32")
args = ARGV.reject { |a| a.start_with?("-l") }
Dir.mktmpdir do |dir|
  args.map!.with_index do |a, k|
    next a unless a.end_with?(".c")

    File.join(dir, "f#{k}.c").tap { |f| File.write(f, llp64(File.read(a))) }
  end
  exit system("gcc", "-m32", "-static", "-nostdlib", "-ffreestanding", "-fno-builtin", "-fno-tree-loop-distribute-patterns", "-fno-pic", "-no-pie",
              "-fno-stack-protector", "-fno-asynchronous-unwind-tables", "-I#{here}", *("-mregparm=3" if ENV["REGPARM"] == "1"), *args, "#{here}/rt.c") || 1
end
