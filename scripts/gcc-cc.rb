#!/usr/bin/env ruby
# The C compiler of the gcc backend, as eccp runs it on EDG's generated C (EDG_C_TO_OBJ_COMPILER). It is gcc, with
# filters on a `-c file.c` compile of EDG's output (other arguments and files are unchanged):
#
# 1. A `#pragma GCC unroll N` line is removed. EDG passes the pragma through from libstdc++ 15's __find_if
#    (bits/stl_algobase.h), and gcc rejects it when a declaration follows it ("for, while or do statement expected
#    before 'auto'"). The pragma is only a loop hint.
#
# 2. EDG emits a class's complete-object destructor (the D1 of the Itanium ABI, when it is an alias of the D2 body)
#    as `extern __inline__`. Under gnu89 inline rules that is no external definition, so a static object whose data
#    refers to D1 (std::filesystem's directory_iterator holds a shared_ptr<_Dir>) does not link. D2 is written
#    without `extern`, weak, as EDG marks COMDAT members; the D1 wrapper is made the same, so both are emitted and
#    the copies of several units merge.
#
# 3. Weak symbols. EDG marks its COMDAT functions and data __attribute__((__weak__)) and GCC honours that, but a
#    non-extern `__inline__` member is an external definition under gnu89, so each object carries a strong copy
#    and the link fails with "multiple definition". The QBE path appends .weak directives for them
#    (scripts/weak-symbols.rb, which also covers `extern __inline__` members). Here the compile stops at the
#    assembly, the directives are appended, and the assembly is assembled to the object.
#
# This is scripts/gcc-cc (bash) ported to Ruby: the same filters, the same order and the same commands; the sed and
# perl filters are done in Ruby. (The aarch64 sret thunks are gone: EDG passes a class result in x8 itself.)
require "fileutils"
require "open3"
require "tmpdir"

ROOT = File.expand_path("..", File.expand_path(File.dirname(__FILE__)))   # (__FILE__ is $0 here; a compiled build has its source's)
CC = ENV["NFCXX_GCC"].to_s.empty? ? "cc" : ENV["NFCXX_GCC"]

# A command run as the bash runs it under set -e: a failure ends the script with its status.
def run!(*cmd)
  return if system(*cmd)

  exit($?.exitstatus || 127)
end

# `command -v NAME` for a program on PATH
def on_path?(name)
  ENV.fetch("PATH", "").split(":").any? do |d|
    f = File.join(d, name)
    File.file?(f) && File.executable?(f)
  end
end

def uname_s
  Open3.capture2("uname", "-s")[0].sub(/\n+\z/, "")
end

host = uname_s
tls_darwin = host == "Darwin"
clang = begin
  out, = Open3.capture2(CC, "--version", err: File::NULL)
  out.match?(/clang/i)
rescue SystemCallError
  false
end
ccbin = on_path?("ccache") && ENV["NFCXX_CCACHE"] != "0" ? ["ccache", CC] : [CC]

tmp = Dir.mktmpdir("gcc-cc")
at_exit { FileUtils.rm_rf(tmp) }

# Runs the command and exits with its status. exec would replace this process, and the at_exit above (which removes the
# temporary directory) would never run; the child's status is passed on, and a signal is reported as 128 + its number.
def run_and_exit(*cmd)
  ok = system(*cmd)
  if ok.nil?
    warn "gcc-cc: cannot run #{cmd.first}: #{$!&.message || "not found"}"
    exit 127
  end
  st = $?
  exit(st.exitstatus || (128 + st.termsig))
end

argv = ARGV.dup
args = []
n = 0
csrc = ""
compile = false
argv.each do |a|
  case a
  when "-c"
    compile = true
    args << a
  when /\A[^-].*\.c\z/   # not -IDIR.c
    csrc = a
    src = File.file?(a) ? File.binread(a) : nil
    filter = src && (
      src.match?(/^[[:space:]]*#pragma GCC unroll/) ||
      (clang && src.include?("static void __tls_init(void)")) ||
      src.match?(/^extern __inline__ __attribute__\(\(visibility\("default"\)\)\) void _ZN.*D1Ev\(/))
    if filter
      n += 1
      f = File.join(tmp, "src#{n}.c")
      lines = src.lines.reject { |l| l.match?(/\A[[:space:]]*#pragma GCC unroll/) }.map do |l|
        l = l.sub("static void __tls_init(void)", "__attribute__((used)) static void __tls_init(void)")
        next l unless tls_darwin

        l.sub(/__asm__\("(_ZTH[^ ]*) = __tls_init"\)/) { %(__asm__("_#{$1} = ___tls_init")) }
      end.join
      # EDG's extern inline complete-object destructors become weak definitions (filter 2)
      lines = lines.lines.map do |l|
        l.sub(/\Aextern __inline__ __attribute__\(\(visibility\("default"\)\)\) void (_ZN.*D1Ev)\(/) do
          "__attribute__((__weak__)) __inline__ __attribute__((visibility(\"default\"))) void #{$1}("
        end
      end.join
      File.binwrite(f, lines)
      args << f
      csrc = f
    else
      args << a
    end
  else
    args << a
  end
end

# 5. EDG writes a file-scope `static __thread` object as a tentative definition, then again with its initializer. GCC 15
#    (its default C23 mode) rejects that redefinition; gnu17, which the C of EDG's output is written for, takes it. The
#    standard is set here unless the caller gave one.
if compile
  args = ["-std=gnu17", *args] unless args.any? { |x| x.start_with?("-std=") }
  # The debug information (docs/notes/reproducible.md): the prefix maps, and no names of the temporary directories
  args.concat(ENV["NFCXX_PREFIX_MAP"].to_s.split("\n"))
  if args.any? { |x| x.match?(/\A-g(gdb)?[1-3]?\z/) }
    args.concat([ENV["TMPDIR"].to_s, tmp].reject(&:empty?).flat_map { |d| [d, File.realpath(d)] }.uniq.map { |d| "-fdebug-prefix-map=#{d}=tmp" })
  end
end

# The output of a `-c ... -o FILE` compile is FILE; without -o, gcc writes the basename.o.
obj = ""
prev = nil
argv.each do |a|
  obj = a if prev == "-o"
  prev = a
end

if compile && !csrc.empty? && File.file?(csrc) && !obj.empty?
  asmf = File.join(tmp, "out.s")
  gsrc = csrc
  # 6. gcc never inlines a function declared weak (another unit's copy could replace it at link time), and EDG marks
  #    every COMDAT function weak. gcc compiles a copy of the C without the COMDAT groups' __weak__ on function
  #    definitions (the object's symbols stay as weak as before, see weak-symbols). NFCXX_WEAK_INLINE=0 compiles the C
  #    as EDG wrote it. Only Linux: on Mach-O the weak attribute is what ld64 coalesces by.
  #    Such a copy is compiled -fno-ipa-ra -fno-ipa-stack-alignment: without the attribute gcc takes the unit's copy of
  #    a COMDAT function for the one that runs, and keeps a caller's values in the registers that copy leaves alone
  #    (or its stack alignment), but the link keeps one copy of each, which may be another unit's, compiled otherwise.
  #    nfcast-rb's Builder::jump kept here.end() in %rsi across a call of std::find<int*>, and when the program's
  #    links chose another unit's std::find (nfcpoly with every language), a forward goto became a backward one.
  if ENV["NFCXX_WEAK_INLINE"] != "0" && host == "Linux" && File.binread(csrc).include?("__weak__)) /* COMDAT group:")
    gsrc = File.join(tmp, "inline.c")
    text = File.binread(csrc).gsub(%r{__attribute__\(\(__weak__\)\) /\* COMDAT group: (\w+) \*/([^;{}]*?)(?<!\w)\1\(}) do
      "/* COMDAT group: #{$1} */#{$2}#{$1}("
    end
    File.binwrite(gsrc, text)
    args += ["-fno-ipa-ra", "-fno-ipa-stack-alignment"] unless clang
  end
  build = []
  skip = false
  args.each do |a|
    if skip
      skip = false
      next
    end
    case a
    when "-c" then build << "-S"
    when "-o"
      build += ["-o", asmf]
      skip = true
    else
      build << (a == csrc ? gsrc : a)
    end
  end
  run!(*ccbin, *build)
  # scripts/weak-symbols.rb, which execs build/weak-symbols once it is built: that executable itself when it is there (no Ruby
  # start for the wrapper), else the wrapper (it builds the tool, or runs NFCXX_WEAK_SYMBOLS_RB)
  weak_exe = File.join(ROOT, "build", "weak-symbols")
  if ENV["NFCXX_WEAK_SYMBOLS_RB"].to_s.empty? && File.executable?(weak_exe)
    run!(weak_exe, csrc, asmf)
  else
    run!(File.join(ROOT, "scripts", "weak-symbols.rb"), csrc, asmf)
  end
  # 7. -flto (NFCXX_LTO=1, docs/notes/pathb-lto.md, "The gcc backend"): the object also carries gcc's own intermediate code
  #    (-ffat-lto-objects), for a link with -flto. gcc's link-time step resolves symbols by what that code declares, so the
  #    symbols the step above made weak in the assembly must be weak in the C: a second compile, of the C as EDG wrote it
  #    (its COMDAT functions weak, which the link-time step inlines once it knows which copy the link keeps) with a
  #    `#pragma weak NAME` for every name that got a .weak directive. That compile's own code is the object's code.
  if ENV["NFCXX_LTO"] == "1" && !clang && host == "Linux"
    names = File.binread(asmf).scan(/^\s*\.weak\s+([A-Za-z_.$][\w.$]*)\s*$/).flatten.uniq
    lsrc = File.join(tmp, "lto.c")
    File.binwrite(lsrc, names.map { |x| "#pragma weak #{x}\n" }.join + "#line 1 \"#{csrc}\"\n" + File.binread(csrc))
    lasm = File.join(tmp, "lto.s")
    lbuild = build.reject { |a| a == "-fno-ipa-ra" || a == "-fno-ipa-stack-alignment" }.map { |a| a == gsrc ? lsrc : (a == asmf ? lasm : a) }
    if system(*ccbin, *lbuild, "-flto", "-ffat-lto-objects", err: File::NULL)
      if File.executable?(weak_exe) && ENV["NFCXX_WEAK_SYMBOLS_RB"].to_s.empty? then run!(weak_exe, csrc, lasm)
      else run!(File.join(ROOT, "scripts", "weak-symbols.rb"), csrc, lasm)
      end
      asmf = lasm
    elsif ENV["NFCXX_LTO_VERBOSE"] == "1"
      warn("gcc-cc: #{csrc}: -flto: gcc refused the unit with its symbols weak; the object has no intermediate code")
    end
  end
  run_and_exit(ENV["NFCXX_AS"] || "as", "-o", obj, asmf)
end
# -flto (NFCXX_LTO=1): a link of objects runs gcc's link-time step on the ones that carry its intermediate code (7 above)
# -fno-lto (NFCXX_LTO=0): the link takes the objects' own code. gcc would otherwise run the step on such objects whatever the
# link's options are, as its linker plugin finds the intermediate code.
if !clang && host == "Linux" && (args & %w[-c -S -E]).empty? && args.any? { |a| a.end_with?(".o") }
  if ENV["NFCXX_LTO"] == "1"
    # the device code of .cu units that this link compiles (docs/notes/cuda-lto.md)
    # (a program of its own: this script is also compiled, without the files that step loads)
    linked = File.join(tmp, "link-args")
    run!(ENV["RUBY"] || (defined?(RbConfig) ? RbConfig.ruby : "ruby"), File.join(ROOT, "scripts", "pathb-lto-cuda.rb"), "--link-args", linked, File.join(tmp, "lto"), *ccbin, *args)
    args = [*File.binread(linked).split("\0").drop(ccbin.size), "-flto=auto"]   # (ccbin: ccache gcc, say)
  end
  args = [*args, "-fno-lto"] if ENV["NFCXX_LTO"] == "0"
end
run_and_exit(*ccbin, *args)
