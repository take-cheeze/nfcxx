#!/usr/bin/env ruby
# frozen_string_literal: true

# psp-gcc (PSP_CC) as the C compiler and linker of tests/pathb-cg/cross.sh mips_psp: a program for PPSSPP's headless emulator
# (psp-run.sh), whose main is psp/main.c's: the test's own is renamed. The tests' C is written for a `long` of 8 bytes, as the IL's l
# is: here it is a long long. -G0: nothing is in the small data, as in the PSP SDK's libraries.
# A FILE.cpp is psp-g++'s, which then links as well.
#   psp-cc.rb [-O1 ...] -o OUT FILE.c FILE.s ... [-lm]
require "shellwords"
require "tmpdir"
require_relative "llp64"

cc = Shellwords.split(ENV["PSP_CC"] || "psp-gcc")
prefix = cc[0].sub(/gcc\z/, "")
cxx = [cc[0].sub(/gcc\z/, "g++")] + cc.drop(1)
sdk = `#{prefix}config --pspsdk-path`.strip
abort("psp-cc: no psp-config") if sdk.empty?
args = ARGV.reject { |a| a == "-lstdc++" }
out = args[args.index("-o") + 1]
qbe = File.join(__dir__, "../../3rd/qbe")   # (its tests' rt.h, and that over newlib)
sources = args.select { |a| a.end_with?(".c", ".s", ".cpp") } + [File.join(qbe, "tools/csky/rt.c")]
flags = args - sources - ["-o", out]
libs = flags.select { |a| a.start_with?("-l") }
flags -= libs
Dir.mktmpdir do |dir|
  objs = sources.each_with_index.map do |s, k|
    o = File.join(dir, "f#{k}.o")
    src = s
    if s.end_with?(".c")
      src = File.join(dir, "f#{k}.c")
      File.write(src, llp64(File.read(s)))
    end
    system(*(s.end_with?(".cpp") ? cxx : cc), "-G0", "-fsigned-char", "-fno-builtin", "-I#{File.dirname(File.expand_path(s))}", "-I#{File.join(qbe, "test/i386")}", *flags, "-c", src, "-o", o) &&
      system("#{prefix}objcopy", "--redefine-sym", "main=pathb_main", o) or exit(1)
    o
  end
  name = File.basename(out)
  ok = system(*(sources.any? { |s| s.end_with?(".cpp") } ? cxx + ["-x", "c"] : cc), "-G0", "-O1", "-I#{sdk}/include", "-L#{sdk}/lib", "-DNAME=\"#{name}\"", "-Wl,--wrap=exit", "-o", out, File.join(__dir__, "psp/main.c"), "-x", "none", *objs, *libs, "-lm") &&
       system("#{prefix}fixup-imports", out)
  exit(ok ? 0 : 1)
end
