# frozen_string_literal: true
#
# `nfcxx --target=csky` and `nfcc --target=csky`: C and C++ for bare-metal C-SKY CK803 (docs/notes/pathb-csky.md). Each
# C or C++ source goes through Path B (scripts/pathb-cc.rb --target=csky); csky-elf-g++ (CSKY_PREFIX) assembles and links,
# with whatever else was on the command line (objects, -T, -nostartfiles, -l ...), as it would for its own objects.
require "rbconfig"
require "tmpdir"
require "fileutils"

def die(message, status = 2)
  warn("nfcxx: #{message}")
  exit(status)
end

prefix = ENV["CSKY_PREFIX"].to_s.empty? ? "csky-elf-" : ENV["CSKY_PREFIX"]
# set by ./nfcc: .c sources are C, and a program of C only links with gcc
cc_driver = ENV["NFCXX_CSKY_C"] == "1"

args = ARGV.dup
compile_only = false
out = nil
front = []   # options of the compile
link = []    # everything the link takes, in order: a source is replaced by its object
sources = {} # index into link => source
cpu = "ck803"
float_abi = "soft"
lto = nil    # -flto, -flto=thin: link-time optimization (docs/notes/pathb-lto.md, "C-SKY")
fat = nil    # -ffat-lto-objects, -fno-fat-lto-objects
until args.empty?
  a = args.shift
  case a
  when "--target=csky" then nil
  when /\A-mcpu=(ck803e?f?)\z/ then cpu = Regexp.last_match(1)
  when "-mfloat-abi=soft", "-mfloat-abi=softfp", "-msoft-float" then float_abi = a.end_with?("softfp") ? "softfp" : "soft"
  # floats in FPU registers across calls: the libraries here pass them in the general ones
  when "-mfloat-abi=hard", "-mhard-float" then die("--target=csky: only -mfloat-abi=soft and softfp are supported")
  when /\A-mcpu=/ then die("--target=csky: unsupported CPU #{a}")
  when "-flto", /\A-flto=(?:auto|full|jobserver|\d+)\z/ then lto = "full"
  when "-flto=thin" then lto = "thin"
  when "-fno-lto" then lto = nil
  when "-ffat-lto-objects" then fat = true
  when "-fno-fat-lto-objects" then fat = false
  when "-c" then compile_only = true
  when "-S", "-E", "--emit-c", "-shared" then die("--target=csky: #{a} is not supported")
  when "-o" then out = args.shift or die("-o needs a file")
  when /\A-o(.+)\z/ then out = Regexp.last_match(1)
  when "-I", "-D", "-U", "-include", "-isystem", "-idirafter"
    v = args.shift or die("#{a} needs a value")
    front.push(a, v)
  when /\A-[IDU]./, /\A-isystem./, /\A-idirafter./, /\A-std=/, "-g", /\A-g[0-3]\z/, "-ffreestanding", "-nostdinc",
       "-funsigned-char", "-fsigned-char", "-fshort-wchar", /\A--ir-opt=/, /\A--keep=/
    front << a
  # Path B always optimizes; the headers ask by these macros (libstdc++ keeps its assertions, with their names and file
  # paths as strings, in a build that is not optimized)
  when "-O0" then nil
  when "-Os", "-Oz" then front.push("-D__OPTIMIZE__", "-D__OPTIMIZE_SIZE__")
  when /\A-O/ then front.push("-D__OPTIMIZE__")
  when /\A-W[^l]/, "-Wall", "-fexceptions", "-ffunction-sections", "-fdata-sections", "-fno-rtti"
    nil   # no effect on Path B
  when "-x" then die("--target=csky: -x is not supported")
  when /\.(c|cc|cpp|cxx|C)\z/
    a.start_with?("-") ? link << a : (sources[link.size] = a; link << nil)
  when "-L", "-l", "-T", "-u"
    link.push(a, args.shift.to_s)
  when /\A-(l|L|Wl,|T|u)./, "-nostartfiles", "-nostdlib", "-nodefaultlibs", "-static", /\A-specs=/, /\A--specs=/,
       /\.(o|a|S|s|ld)\z/
    link << a
  else
    die("--target=csky: unsupported option #{a}")
  end
end
die("no input files") if sources.empty? && link.empty?
die("-o with -c takes one source") if compile_only && out && sources.size > 1

die("--target=csky: -mfloat-abi=softfp needs -mcpu=ck803f or ck803ef") if float_abi == "softfp" && !cpu.end_with?("f")
machine = ["-mcpu=#{cpu}"]
machine << "-mfloat-abi=#{float_abi}" if float_abi == "softfp"
# ld refuses to mix DSP objects with the toolchain's ck803 libraries, which carry no DSP attribute
link_machine = cpu.end_with?("803e", "803ef") ? machine + ["-Wl,--no-warn-mismatch"] : machine
front += ["--csky-cpu=#{cpu}", "--csky-float-abi=#{float_abi}"]
pathb_cc = File.join(__dir__, "pathb-cc.rb")
compile_env = { "CSKY_PREFIX" => prefix }
if lto
  compile_env["NFCXX_LTO"] = "1"
  compile_env["NFCXX_LTO_SLIM"] = "1" if fat == false
end
status = 0
Dir.mktmpdir("nfcxx-csky") do |tmp|
  sources.each do |i, src|
    stem = File.basename(src).sub(/\.[^.]*\z/, "")
    obj = if compile_only then out || "#{stem}.o"
          else File.join(tmp, "#{i}-#{stem}.o")
          end
    opts = front.dup
    # .c compiled by nfcxx is C++, as with the host targets; nfcc compiles it as C
    opts.unshift("-std=c11") if src.end_with?(".c") && opts.none? { |o| o.start_with?("-std=") } && cc_driver
    system(compile_env, RbConfig.ruby, pathb_cc, "--target=csky", *opts, src, "-o", obj)
    unless $?.success?
      status = $?.exitstatus || 1
      break
    end
    link[i] = obj
  end
  next if status != 0 || compile_only

  rt = IO.popen({ "CSKY_PREFIX" => prefix }, [RbConfig.ruby, File.join(__dir__, "csky-rt.rb")], &:read).chomp
  die("cannot build lib/csky", 1) unless $?.success?
  link << rt
  command = ["#{prefix}#{cc_driver && sources.values.all? { |s| s.end_with?(".c") } ? "gcc" : "g++"}", *link_machine, *link,
             "-o", out || "a.out"]
  if lto
    text = IO.popen({ "CSKY_PREFIX" => prefix, "NFCXX_LTO_MODE" => lto },
                    [RbConfig.ruby, File.join(__dir__, "pathb-lto.rb"), "--dir=#{File.join(tmp, "lto")}", "--", *command], &:read)
    die("the link-time optimization failed", 1) unless $?.success?
    command = text.split("\n")
  end
  system(*command)
  status = $?.exitstatus || 1
end
exit(status)
