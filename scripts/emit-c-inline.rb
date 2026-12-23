#!/usr/bin/env ruby
# Lets the C compiler inline the inline and template functions of nfcxx --emit-c's output.
#   scripts/emit-c-inline.rb prog.c > fast.c
#
# EDG marks each such function __weak__, and gcc never inlines a weak function: another unit's copy could replace it at
# link time. Here the attribute comes off those definitions and the symbol is made weak by an assembler directive instead,
# which the compiler does not see, so several units of one program still link (ELF targets only). This is what
# scripts/gcc-cc.rb does for nfcxx's own gcc builds.
#
# If two units are compiled differently (optimization or -m options), compile them with -fno-ipa-ra
# -fno-ipa-stack-alignment: gcc takes the unit's own copy of such a function for the one that runs, and the link may
# keep another's.
abort "usage: emit-c-inline.rb FILE.c > OUT.c" unless ARGV.size == 1
names = []
text = File.binread(ARGV[0]).gsub(%r{__attribute__\(\(__weak__\)\) /\* COMDAT group: (\w+) \*/([^;{}]*?)(?<!\w)\1\(}) do
  names << $1
  "/* COMDAT group: #{$1} */#{$2}#{$1}("
end
$stdout.binmode.write(text, "\n", names.uniq.map { |n| "__asm__(\".weak #{n}\");\n" }.join)
