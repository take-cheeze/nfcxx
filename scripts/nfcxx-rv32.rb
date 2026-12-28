# frozen_string_literal: true
#
# `nfcxx --target=rv32i` (and rv32, with the M extension) and `nfcc` of the same: C and C++ for bare-metal 32-bit RISC-V, ILP32 with
# soft float (docs/notes/pathb-cg.md, "riscv32"). Each C or C++ source goes through Path B (scripts/pathb-cc.rb); riscv32-none-elf-g++
# (RV32_PREFIX) assembles and links, with whatever else was on the command line (objects, -T, -nostartfiles, -l ...).
require "rbconfig"
require "tmpdir"
require_relative "pathb-rv32"

def die(message, status = 2)
  warn("nfcxx: #{message}")
  exit(status)
end

# set by ./nfcc: .c sources are C, and a program of C only links with gcc
cc_driver = ENV["NFCXX_CSKY_C"] == "1"

args = ARGV.dup
target = nil
compile_only = false
out = nil
front = []   # options of the compile
link = []    # everything the link takes, in order: a source is replaced by its object
sources = {} # index into link => source
asm = {}     # index into link => assembly source
deps = []    # -MD, -MP and their kind: the toolchain's preprocessor writes each object's dependency file
dep_file = nil
until args.empty?
  a = args.shift
  case a
  when /\A--target=(rv32i?)\z/ then target = Regexp.last_match(1)
  when "-mabi=ilp32" then nil
  when /\A-mabi=/, /\A-march=/
    # (the headers and libraries are chosen by the target's name)
    die("--target=rv32, rv32i: #{a} is not supported") unless a.match?(/\A-march=rv32i(2p\d)?(_?m(2p\d)?)?(_(zicsr|zifencei)(2p\d)?)*\z/)
  when "-c" then compile_only = true
  when "-MD", "-MMD", "-MP" then deps << a
  when "-MF" then dep_file = args.shift or die("-MF needs a file")
  when "-S", "-E", "--emit-c", "-shared", /\A-flto/ then die("--target=rv32, rv32i: #{a} is not supported")
  when "-o" then out = args.shift or die("-o needs a file")
  when /\A-o(.+)\z/ then out = Regexp.last_match(1)
  when "-I", "-D", "-U", "-include", "-isystem", "-idirafter"
    v = args.shift or die("#{a} needs a value")
    front.push(a, v)
  when /\A-[IDU]./, /\A-isystem./, /\A-idirafter./, /\A-std=/, "-g", /\A-g[0-3]\z/, "-ffreestanding", "-nostdinc",
       "-funsigned-char", "-fsigned-char", "-fshort-wchar", /\A--ir-opt=/, /\A--keep=/
    front << a
  when "-fno-exceptions" then front << "--no_exceptions"
  when "-fno-rtti" then front << "--no_rtti"
  # Path B always optimizes; the headers ask by these macros
  when "-O0" then nil
  when "-Os", "-Oz" then front.push("--optsize", "-D__OPTIMIZE__", "-D__OPTIMIZE_SIZE__")
  when /\A-O/ then front.push("-D__OPTIMIZE__")
  when /\A-W[^l]/, "-w", "-Wall", "-fexceptions", "-ffunction-sections", "-fdata-sections", "-fomit-frame-pointer", "-fno-builtin",
       "-fno-common", "-fno-use-cxa-atexit", "-fno-threadsafe-statics", "-fno-stack-protector", "-no-pie",
       "-nostdinc++" # (the headers are the -isystem ones and the toolchain's, as without it)
    nil   # no effect on Path B
  when "-x" then die("--target=rv32, rv32i: -x is not supported")
  when /\.(c|cc|cpp|cxx|C)\z/
    a.start_with?("-") ? link << a : (sources[link.size] = a; link << nil)
  when /\A[^-].*\.[sS]\z/
    asm[link.size] = a
    link << a
  when "-L", "-l", "-T", "-u"
    link.push(a, args.shift.to_s)
  when /\A-(l|L|Wl,|T|u)./, "-nostartfiles", "-nostdlib", "-nodefaultlibs", "-static", "-N", /\A-specs=/, /\A--specs=/,
       /\.(o|a|ld)\z/
    link << a
  else
    die("--target=rv32, rv32i: unsupported option #{a}")
  end
end
die("no input files") if sources.empty? && link.empty?
die("-o with -c takes one source") if compile_only && out && sources.size + asm.size > 1

pathb_cc = File.join(__dir__, "pathb-cc.rb")
status = 0
Dir.mktmpdir("nfcxx-rv32") do |tmp|
  sources.each do |i, src|
    stem = File.basename(src).sub(/\.[^.]*\z/, "")
    obj = if compile_only then out || "#{stem}.o"
          else File.join(tmp, "#{i}-#{stem}.o")
          end
    opts = front.dup
    # .c compiled by nfcxx is C++, as with the host targets; nfcc compiles it as C
    opts.unshift("-std=c11") if src.end_with?(".c") && opts.none? { |o| o.start_with?("-std=") } && cc_driver
    system(RbConfig.ruby, pathb_cc, "--target=#{target}", *opts, src, "-o", obj)
    unless $?.success?
      status = $?.exitstatus || 1
      break
    end
    link[i] = obj
    next if (deps & %w[-MD -MMD]).empty?

    # the options that decide which files are read
    pp = []
    front.each_with_index do |o, n|
      pp << o if o.match?(/\A(-[IDU]|-isystem|-idirafter|-std=|-nostdinc\z|-include)/) || (n > 0 && %w[-I -D -U -include -isystem -idirafter].include?(front[n - 1]))
    end
    cxx = !(cc_driver && src.end_with?(".c"))
    ok = system("#{PathbRv32.prefix}#{cxx ? "g++" : "gcc"}", "-march=#{PathbRv32.march(target)}", "-mabi=ilp32", *pp,
                deps.include?("-MMD") ? "-MM" : "-M", *(deps & %w[-MP]), "-MT", obj, "-MF", dep_file || obj.sub(/(\.[^.\/]*)?\z/, ".d"), src)
    unless ok
      status = 1
      break
    end
  end
  next if status != 0
  if compile_only
    # assembly is the toolchain's own, and so are its options (-MD, -D, -I ...)
    asm.each_value do |src|
      unless system("#{PathbRv32.prefix}gcc", "-march=#{PathbRv32.march(target)}_zicsr_zifencei", "-mabi=ilp32", "-c", *front.grep_v(/\A(--|-O|-D__OPTIMIZE)/), *deps,
                    src, "-o", out || "#{File.basename(src, ".*")}.o")
        status = 1
        break
      end
    end
    next
  end

  gxx = !(cc_driver && sources.values.all? { |s| s.end_with?(".c") })
  system("#{PathbRv32.prefix}#{gxx ? "g++" : "gcc"}", "-march=#{PathbRv32.march(target)}", "-mabi=ilp32", *link, "-o", out || "a.out")
  status = $?.exitstatus || 1
end
exit(status)
