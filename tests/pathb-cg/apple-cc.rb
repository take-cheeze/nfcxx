#!/usr/bin/env ruby
# frozen_string_literal: true

# A C compiler and linker for macOS that makes a program for Linux on the same processor, for the tests of tools/pathb-cg -t arm64_apple
# and amd64_apple on a machine without macOS. clang compiles the C (its calling convention is the one to agree with) and assembles each file as Mach-O, whose
# result is thrown away: what counts is that it is valid. The same assembly in ELF's terms is then what is linked: other relocation names
# and sections, no leading underscore, and in the place of the C library's variadic functions (arm64) those of runtime() below.
#   apple-cc.rb [--x86_64] [-O1 ...] -o OUT FILE.c FILE.cpp FILE.s ... [-lm -lstdc++]
require "open3"
require "tmpdir"

X64 = !ARGV.delete("--x86_64").nil?
CPU = X64 ? "x86_64" : "aarch64"
PREFIX = RUBY_PLATFORM.start_with?(CPU) ? "" : "#{CPU}-linux-gnu-"
TARGET = %W[clang -target #{X64 ? "x86_64" : "arm64"}-apple-macos13].freeze
VARIADIC = (X64 ? [] : %w[printf vprintf snprintf]).freeze

HEADERS = {
  "stdio.h" => "#include <stddef.h>\n#include <stdarg.h>\nint printf(const char *, ...); int vprintf(const char *, va_list); int snprintf(char *, size_t, const char *, ...);\nint puts(const char *); int putchar(int); int fflush(void *);\n#define stdout ((void *)0)\n",
  "stdlib.h" => "#include <stddef.h>\nvoid exit(int); void abort(void); void *malloc(size_t); void *calloc(size_t, size_t); void free(void *); int atoi(const char *);\n",
  "string.h" => "#include <stddef.h>\nvoid *memcpy(void *, const void *, size_t); void *memset(void *, int, size_t); int memcmp(const void *, const void *, size_t);\n" \
                "int strcmp(const char *, const char *); size_t strlen(const char *);\n",
  "math.h" => "double fabs(double); double sqrt(double); float fabsf(float); double floor(double); double sin(double); double cos(double);\n" \
              "#define NAN __builtin_nanf(\"\")\n#define INFINITY __builtin_inff()\n#define isnan(x) __builtin_isnan(x)\n#define isinf(x) __builtin_isinf(x)\n",
  "inttypes.h" => "#include <stdint.h>\n#define PRIx64 \"llx\"\n#define PRId64 \"lld\"\n#define PRIu64 \"llu\"\n",
  "signal.h" => "#define SIGSEGV 11\nvoid (*signal(int, void (*)(int)))(int);\n",
  "setjmp.h" => "typedef long jmp_buf[64];\nint setjmp(jmp_buf) __attribute__((returns_twice)); void longjmp(jmp_buf, int) __attribute__((noreturn));\n"
}.freeze

def run(*cmd)
  out, st = Open3.capture2e(*cmd)
  return out if st.success?

  warn "#{cmd.join(" ")}:\n#{out.lines.first(12).join}"
  exit 1
end

# (the arguments of a variadic call are all on the stack, 8 bytes each: an AAPCS64 va_list without registers reads them. And a
# thread-local variable's function, which keeps no register that a call may change; a variable has up to 256 bytes)
TLV = "void *mac_tlv(void **d) { static __thread struct { void **d; void *p; } of[64]; int k = 0; while (of[k].d && of[k].d != d) k++;\n" \
      "  if (!of[k].d) of[k].d = d, of[k].p = memcpy(aligned_alloc(16, 256), d[2], 256); return of[k].p; }\n"
def runtime
  if X64
    return "#include <stdlib.h>\n#include <string.h>\n#{TLV}__asm__(\".globl _tlv_bootstrap\\n_tlv_bootstrap: sub $8, %rsp\\n call mac_tlv\\n add $8, %rsp\\n mov $-1, %rcx\\n\"\n" +
           %w[rdx rsi rdi r8 r9 r10 r11].map { |r| "\"mov %rcx, %#{r}\\n\"" }.join + (0..15).map { |k| "\"movq %rcx, %xmm#{k}\\n\"" }.join + "\"ret\\n\");\n"
  end

  "#include <stdarg.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\nstruct va { void *stack, *gr, *vr; int go, vo; };\n" \
    "#define VA(p) struct va v = {p, 0, 0, 0, 0}; va_list ap; __builtin_memcpy(&ap, &v, sizeof v)\n" \
    "int mac_vprintf(const char *f, void *p) { VA(p); return vprintf(f, ap); }\n" \
    "int mac_vsnprintf(char *s, size_t n, const char *f, void *p) { VA(p); return vsnprintf(s, n, f, ap); }\n" \
    "#{TLV}__asm__(\".globl mac_printf, mac_snprintf, _tlv_bootstrap\\nmac_printf: mov x1, sp\\n b mac_vprintf\\nmac_snprintf: mov x3, sp\\n b mac_vsnprintf\\n\"\n" \
    "\"_tlv_bootstrap: stp x29, x30, [sp, -16]!\\n bl mac_tlv\\n ldp x29, x30, [sp], 16\\n mov x16, -1\\n\"\n" +
    ((1..15).map { |k| "\"mov x#{k}, x16\\n\"" } + (0..31).map { |k| "\"dup v#{k}.2d, x16\\n\"" unless (8..15).cover?(k) }).compact.join("\n") +
    "\"mov x17, x16\\n ret\\n\");\n"
end

class Elf
  def initialize = @refs = []

  def sections(name)
    case name
    when /__text\b/ then "\t.text"
    when /__gcc_except_tab/ then "\t.section .gcc_except_table,\"a\""
    when /mod_init_func/ then "\t.section .init_array,\"aw\""
    when /\A__TEXT/ then "\t.section .rodata"
    else "\t.data"
    end
  end

  def dwref(sym)
    sym = sym.delete("\"")
    @refs |= [sym]
    "DW.ref.#{sym}"
  end

  def line(l)
    l = X64 ? l.sub(/@tlvp\b/i, "@GOTPCREL") : l.sub(/;[^"]*$/, "")
    case l
    when /^\s*\.(ascii|asciz|file)\b/ then l
    when /^\s*\.(build_version|subsections_via_symbols|loh|weak_reference|no_dead_strip)\b/ then nil
    when /^\s*\.section\s+(.*)/ then sections($1)
    when /^\s*\.zerofill\s+\w+,\w+,([^,]+),(\d+),(\d+)/ then "\t.data\n\t.p2align #{$3}\n#{$1}:\n\t.zero #{$2}"
    when /^\s*\.tbss\s+([^,]+),\s*(\d+),\s*(\d+)/ then "\t.data\n\t.p2align #{$3}\n#{$1}:\n\t.zero #{$2}"
    when /^\s*\.comm\s+([^,]+),(\d+),(\d+)/ then "\t.comm #{$1},#{$2},#{1 << $3.to_i}"
    when /^\s*\.private_extern\s+(.*)/ then "\t.hidden #{$1}"
    when /^\s*\.weak_def\w*\s+(.*)/ then "\t.weak #{$1}"
    when /^\s*\.cfi_personality\s+\w+, (\S+)/ then "\t.cfi_personality 0x9b, #{dwref($1)}"
    when /^\s*\.cfi_lsda\s+\w+, (\S+)/ then "\t.cfi_lsda 0x1b, #{$1}"
    when /^\s*\.cfi/ then l.gsub(/\bw(\d+)/, 'x\1')
    when /^\s*\.long\s+(\S+)@GOT(-|PCREL\+4)/ then "\t.long #{dwref($1)}-."
    else
      return l if X64

      l.gsub(/([\w.$"]+)@(got|tlvp)page\b/i, ':got:\1').gsub(/([\w.$"]+)@(got|tlvp)pageoff\b/i, ':got_lo12:\1')
       .gsub(/([\w.$"]+)@pageoff\b/i, ':lo12:\1').gsub(/([\w.$"]+)@page\b/i, '\1')
    end
  end

  def convert(text)
    out = text.lines(chomp: true).filter_map { |l| line(l) }
    # (ld gives the local symbols of one section one entry of the table)
    text.scan(/([\w.$]+)@(?:got|tlvp)page\b/i).flatten.uniq.each { |x| out << "\t.globl #{x}" }
    @refs.each { |r| out << "\t.weak DW.ref.#{r}\n\t.section .data.rel.local.DW.ref.#{r},\"awG\",@progbits,DW.ref.#{r},comdat\n\t.p2align 3\nDW.ref.#{r}:\n\t.quad #{r}" }
    "#{out.join("\n")}\n\t.section .note.GNU-stack,\"\",@progbits\n"
  end
end

out = nil
files = []
flags = []
libs = []
args = ARGV.dup
while (a = args.shift)
  case a
  when "-o" then out = args.shift
  when /\A-l/ then libs << a
  when /\A-/ then flags << a
  when "c" then nil
  else files << a
  end
end
Dir.mktmpdir do |dir|
  HEADERS.each { |n, s| File.write("#{dir}/#{n}", s) }
  objs = files.each_with_index.map do |f, k|
    p = "#{dir}/f#{k}"
    if f.end_with?(".s") then text = File.read(f)
    else
      run(*TARGET, *flags, f.end_with?(".cpp") ? "-fno-builtin" : "-ffreestanding", "-fno-stack-protector", *(X64 ? [] : %w[-mllvm -aarch64-neon-syntax=generic]), "-I#{dir}", "-S", "-o", "#{p}.s", f)
      text = File.read("#{p}.s")
    end
    run(*TARGET, "-c", "-o", "#{p}.macho", f) if f.end_with?(".s")
    File.write("#{p}.e.s", Elf.new.convert(text))
    run("#{PREFIX}gcc", *(X64 ? [] : ["-march=armv8.1-a"]), "-c", "-o", "#{p}.o", "#{p}.e.s")
    names = run("#{PREFIX}nm", "-j", "#{p}.o").split.uniq.select { |s| s.start_with?("_", "DW.ref._") }
    File.write("#{p}.map", names.map { |s| t = s.sub(/\A(DW\.ref\.)?_/, '\1'); "#{s} #{VARIADIC.include?(t) ? "mac_#{t}" : t}\n" }.join)
    run("#{PREFIX}objcopy", "--redefine-syms=#{p}.map", "#{p}.o")
    "#{p}.o"
  end
  File.write("#{dir}/rt.c", runtime)
  run("#{PREFIX}gcc", "-O1", "-w", "-static", "-o", out, *objs, "#{dir}/rt.c", *libs)
end
