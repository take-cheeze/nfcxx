#!/usr/bin/env ruby
# Path B compiler: one C++ file to an object file.
#   EDG front end (lowered IL) -> typed IR (be/nfcxx_ir.c) -> QBE IL -> tools/pathb-cg (or QBE) -> assembler
#   the QBE IL is the SSA route (scripts/pathb-ssa-build) by default; --emitter=mruby selects scripts/pathb-qbe-emit.rb
#   (run by scripts/mrb.rb), and a unit the SSA route does not fully emit falls back to it with a message on stderr.
#   The mruby pipeline is what tests/pathb-qbe/run.sh validates. Hosted by default (the host g++'s C++ library headers, see scripts/host-sys.rb).
# Usage: scripts/pathb-cc.rb [options] [-std=c++NN] [-I dir | -Idir] [-Dmacro] [-Umacro] [--freestanding] file.cpp -o out.o
# This is scripts/pathb-cc (bash) ported to Ruby: the same options (see the bash script's header), the same stages in the
# same order, and the same exit statuses. The options below are what the nfcxx driver passes; each has an environment
# variable as a fallback, and the flag wins when both are given.
#   --keep=DIR, --timeout=SEC (NFCXX_PATHB_TIMEOUT, default 300; 0: no limit; a stage over it is stopped with status 124),
#   --safe-pointers, --asan, --sanitize=LIST, --ir-opt=LIST, --ir-opt-max=BYTES, --emitter=ssa|mruby, --i386, --regparm=3,
#   --lto (NFCXX_LTO=1), --lto-slim (NFCXX_LTO_SLIM=1), --lto-ir=FILE (link-time optimization, docs/notes/pathb-lto.md),
#   --m16, --target=mingw64 (Windows x64), --pic, --no-pie, --long-double=trap, --trap-checks, --no-fp, --as-opt=OPT, --vectorize-assoc, --no-unwind, --no-sibling-calls, --vectorize (default on amd64 Linux with the SSA emitter), --no-vectorize, --avx2, --avx512, --zmm, --zmmbw, --no-null-faults.
# Exit status: 0 done; 3 the IR has a node, type or marker the emitter refuses (reason on stderr); 98 nothing here compiles the IL (no
# code generator, or IL that tools/pathb-cg does not take): the drivers end the build then, not with gcc; anything else failed.
# x86-64, i386 and arm64 Linux objects are assembled by tools/qbe-as (docs/notes/pathb-qbe-as.md); NFCXX_PATHB_AS=gas: by GNU as.
# Needs the Path B harness (scripts/setup-pathb.sh; PATHB_CPFE, PATHB_BASE) and a C++ compiler for tools/pathb-cg, which is built at the first
# compile. NFCXX_QBE=PATH: another code generator with its command line, for the SSA route.
require "digest"
require "fileutils"
require "open3"
require "tmpdir"
require "rbconfig"
require_relative "host-sys"
require_relative "nfcxx-mrbbc"
require_relative "pathb-vec-helpers"

ROOT = File.expand_path("..", File.expand_path(File.dirname(__FILE__)))   # (__FILE__ is $0 here; a compiled build has its source's)
# (a compiled build, scripts/nfcxx-mrbbc.rb, has no RbConfig: the ruby on PATH)
RUBY = ENV["RUBY"].to_s.empty? ? (defined?(RbConfig) ? RbConfig.ruby : "ruby") : ENV["RUBY"]

def die(message, status = 2)
  warn message
  exit status
end

# A command run as the bash runs it under set -e: its failure ends the script with its status.
def run!(*cmd, **io)
  return if system(*cmd, **io)

  exit($?.exitstatus || 127)
end

# The driver's -fborrowck (NFCXX_BORROWCK=1): this command twice at the same time, as the borrow check (--borrow-gate, below) and as
# the compile. The status is the compile's, or 97 when the check failed: the driver ends the build then, whatever its route, and does
# not try gcc. The compile writes beside OUT, which its object becomes once the check has passed; what it says is printed after the
# check's, and not at all when the check failed.
def check_beside(out)
  # (an output that is no regular file, /dev/null, is written directly)
  tmp = File.file?(out) || !File.exist?(out) ? "#{out}.borrowck#{Process.pid}.o" : out
  dir = Dir.mktmpdir("pathb-cc")
  said = File.join(dir, "err")
  cmd = NfcxxMrbbc.script_command("pathb-cc.rb", RUBY)
  env = { "NFCXX_BORROWCK" => "0" }
  # One parse serves both: the compile's front end also writes the IR that the check waits for (borrow_ir_from).
  shared = File.join(dir, "borrow.ir")
  check = Process.spawn(*cmd, "--borrow-gate", "--borrow-in=#{shared}", *ARGV)
  build = Process.spawn(env, *cmd, "--borrow-out=#{shared}", *ARGV, "-o", tmp, err: said)
  status = lambda do |pid|
    Process.wait(pid)
    $?.exitstatus || (128 + $?.termsig)
  end
  built = status.call(build)
  # The front end writes the check's IR in a child that the compile does not wait for: a compile that ends first leaves it
  # writing SHARED.part. (In this order: the child renames that to SHARED.)
  File.write("#{shared}.built", "")
  File.write("#{shared}.none", "") unless File.file?("#{shared}.part") || File.file?(shared)
  checked = status.call(check)
  checked = 0 if ENV["NFCXX_BORROWCK"] == "warn"   # (whatever became of the check, it stops no build)
  if checked == 0
    $stderr.write(File.binread(said))
    File.rename(tmp, out) if tmp != out && built == 0 && File.file?(tmp)
  end
  checked == 0 ? built : 97
ensure
  FileUtils.rm_rf(dir) if dir
  FileUtils.rm_f(tmp) if tmp && tmp != out
end

# --borrow-in=FILE: waits for the compile beside this check to have written FILE. False when it wrote none (its front end failed, or
# does not write it), ten minutes after the compile ended (its writer died), or when the build is gone (its directory, or for an
# hour): the check then runs the front end itself.
def borrow_ir_from(file)
  return false if file.empty?

  after = 0
  720_000.times do
    return true if File.file?(file)
    return false if File.file?("#{file}.none") || !File.directory?(File.dirname(file))

    # (the printer may write nothing for minutes, so a FILE.part that does not grow says nothing about its writer)
    after += 1 if File.file?("#{file}.built")
    return false if after >= 120_000
    sleep 0.005
  end
  false
end

# NFCXX_CSKY_AS: another assembler with GNU as's command line ("gas": the toolchain's). A method, not top-level locals:
# the compiled helper refuses the script once the top level uses a few more registers.
def csky_assembler(prefix)
  as = ENV["NFCXX_CSKY_AS"].to_s
  return "#{prefix}as" if as == "gas"
  return as unless as.empty?

  run!(RUBY, File.join(ROOT, "scripts", "csky-as.rb"), "--quiet") # builds it when a source changed
  File.join(ROOT, "build", "csky", "csky-as")
end

# The parts of tools/qbe-as (a list: the compiled helper has no Dir.glob)
QBE_AS_SOURCES = %w[base.h qbe-as.h x86-encode.h x86-avx512.h arm64-encode.h riscv64-encode.h ../../be/nfcxx_repro.h main.cpp parse.cpp macro.cpp x86.cpp arm64.cpp sve.cpp coff.cpp macho.cpp riscv64.cpp object.cpp dwarf.cpp].freeze

# The path of tools/qbe-as's executable, built first when a source is newer, or nil when it cannot be had (no C++ compiler, a
# tree that cannot be written). A failed build is not tried again until a source changes (build/qbe-as/qbe-as.failed). It is always
# a build of the host's c++ for this machine: CXX may be a cross compiler, or nfcxx, which would come back here.
def qbe_as_executable = built_tool("qbe-as", QBE_AS_SOURCES)

# The same for tools/NAME, which scripts/NAME.rb builds as build/NAME/NAME.
def built_tool(name, sources)
  exe = File.join(ROOT, "build", name, name)
  srcs = sources.map { |f| File.join(ROOT, "tools", name, f) }.select { |f| File.file?(f) }
  fresh = ->(path) { File.file?(path) && srcs.none? { |f| File.mtime(f) > File.mtime(path) } }
  return exe if fresh.call(exe)
  return nil if srcs.empty? || fresh.call("#{exe}.failed")

  build = [RUBY, File.join(ROOT, "scripts", "#{name}.rb"), "--quiet"]
  system({ "CXX" => "c++" }, *build, err: File::NULL) && fresh.call(exe) ? exe : nil
end

# The parts of tools/pathb-cg, Path B's own code generator (docs/notes/pathb-cg.md)
PATHB_CG_SOURCES = %w[ir.h isel.h emit.h a64.h main.cpp parse.cpp promote.cpp opt.cpp frame.cpp fpmath.cpp vec.cpp slp.cpp regalloc.cpp x64-isel.cpp x64-emit.cpp a64-isel.cpp a64-emit.cpp
                      r64-isel.cpp r64-emit.cpp long.cpp csky-lower.cpp csky-isel.cpp csky-emit.cpp mips-isel.cpp mips-emit.cpp].freeze
PATHB_CG_TARGETS = %w[amd64_sysv amd64_apple amd64_win arm64 arm64_apple rv64].freeze   # QBE's names

# Assembles x86-64, i386 (--m16 too), arm64 and riscv64 ELF with tools/qbe-as, whose objects are those of "cc -c", Windows x64 COFF, as MinGW's as,
# and Mach-O for macOS 11 and later, as clang's (MACOSX_DEPLOYMENT_TARGET leaves it to "cc -c", which knows it).
# False when it does not take the file (status 3), which "cc -c" (or MinGW's as) then assembles. NFCXX_PATHB_AS: "gas" never uses it; "qbe-as" makes it an error when it cannot be
# built. ERR: a file for its messages.
def own_assembler?(target, asopt, s_path, out, err)
  as = ENV["NFCXX_PATHB_AS"].to_s
  return false if as == "gas"

  die("pathb-cc: NFCXX_PATHB_AS=#{as}: qbe-as or gas") unless as.empty? || as == "qbe-as"
  arch = { "amd64_sysv" => "x86_64", "i386" => "i386", "arm64" => "arm64", "rv64" => "riscv64", "amd64_win" => "x86_64",
           "amd64_apple" => "x86_64", "arm64_apple" => "arm64", "rv32" => "riscv32", "rv32i" => "riscv32", "rv32f" => "riscv32", "rv32d" => "riscv32" }[target]
  return false if arch.nil?

  apple = target.end_with?("_apple")
  return false if apple && !ENV["MACOSX_DEPLOYMENT_TARGET"].to_s.empty?

  exe = qbe_as_executable
  if exe.nil?
    die("pathb-cc: tools/qbe-as cannot be built (scripts/qbe-as.rb)") unless as.empty? && ENV["NFCXX_PATHB_FALLBACK"] != "none"
    return false
  end
  format = target == "amd64_win" ? "coff" : apple ? "macho" : "elf"
  rc = status_of(exe, "--arch=#{arch}", "--format=#{format}", *asopt, "-o", out, s_path, err: err)
  return true if rc == 0
  return false if rc == 3

  warn(File.read(err))
  exit rc
end

# The status of a command, whatever it is (a killed command has 128 + the signal).
def status_of(*cmd, **io)
  return 0 if system(*cmd, **io)

  $?.exitstatus || (128 + ($?.termsig || 0))
end

# Link-time optimization (docs/notes/pathb-lto.md). --lto: the object also carries the unit's IR, as the front end wrote it, in
# the section .nfcxx.lto (SHF_EXCLUDE: the link drops it), so the object is complete and links as any other. --lto-ir=FILE: the
# input is an IR module (the units of a link merged by scripts/pathb-lto-merge.rb) and the IR passes run on it.
# A constant, not top-level locals (see csky_assembler).
LTO = { on: false, ir: nil, flags: [], off: nil, slim: false, emit: nil, part: nil, parted: false }

# The options of this compile that the compile of the merged module must repeat: what changes the code, not what the front end
# reads. Units merge only when these are the same (so a unit with --asan merges with the other --asan units only). An option
# under which the IR is not stored sets LTO[:off] to it: the other targets have no section to carry the IR, and a .cu host
# unit belongs to its device unit.
LTO_SAME = ["--target=mingw64", "--target=csky", "--target=rv32", "--target=rv32i", "--target=rv32f", "--target=rv32d", "--no-pie", "--i386", "--target=linux_i686", "--regparm=3", "--m16", "--pic", "--long-double=trap", "--trap-checks",
            "--no-fp", "--no-unwind", "--no-sibling-calls", "--vectorize", "--no-vectorize", "--vectorize-assoc", "--avx2", "--avx512", "--zmm", "--zmmbw", "--fma", "--math=lib", "--math=noerrno", "--optsize", "-O0", "-O1", "-O2", "-O3", "-O4", "-Os", "-Og", "-Oz", "--no-null-faults", "--asm", "-ffunction-sections",
            "-fno-function-sections", "-fdata-sections", "-fno-data-sections", "-nostdinc", "-ffreestanding", "--asan",
            "--safe-pointers", "--profile"].freeze
LTO_SAME_PREFIX = ["--sanitize=", "--csky-cpu=", "--csky-float-abi=", "--stack-protector=", "--ir-opt=", "--ir-opt-max=", "--emitter=", "--as-opt=", "--timeout=", "--profile-ir"].freeze
LTO_OFF = ["--cuda", "--borrow-gate", "--proof-gate"].freeze
def lto_scan(args)
  LTO[:on] = true if ENV["NFCXX_LTO"] == "1"   # the drivers' -flto
  LTO[:slim] = true if ENV["NFCXX_LTO_SLIM"] == "1"   # the drivers' -fno-fat-lto-objects
  args.each do |x|
    if x == "--lto" then LTO[:on] = true
    elsif x.start_with?("--lto-emit-ir=") then LTO[:emit] = x.delete_prefix("--lto-emit-ir=")
    elsif x.start_with?("--lto-part=") then LTO[:part] = x.delete_prefix("--lto-part=")
    elsif x == "--lto-slim" then LTO[:slim] = true
    elsif x == "--lto-fat" then LTO[:slim] = false
    elsif x.start_with?("--lto-ir=") then LTO[:ir] = x.delete_prefix("--lto-ir=")
    elsif LTO_SAME.include?(x) || LTO_SAME_PREFIX.any? { |p| x.start_with?(p) } then LTO[:flags] << x
    elsif x == "--lto-c" then LTO[:c] = true   # the merged module of C units (--profile: no exit hook on unwind; C-SKY: no unwind tables)
    elsif LTO_OFF.include?(x) then LTO[:off] ||= x
    elsif x =~ /\A-g(gdb)?[0-3]?\z/ then LTO[:flags] << x   # the IR's (loc "FILE" LINE) statements name their file
    end
  end
end

# The stored form of a unit: gzip of a line "nfcxx-lto KIND OPTIONS" and the IR. KIND is 1 for an object that also has the
# unit's code and 1s for a slim one. Returns the file, or nil.
def lto_payload(ir_path, tmp, extra, kind)
  payload = File.join(tmp, "lto.payload")
  File.binwrite(payload, "nfcxx-lto #{kind} #{(LTO[:flags] + extra).uniq.join("\x1f")}\n" + File.binread(ir_path))
  system("gzip", "-1", "-n", "-f", payload) ? "#{payload}.gz" : nil
end

# The code options of a unit that came from the environment or the source's kind (lto_embed's EXTRA)
def lto_extra(safe_on, asan_on, prof_on, src, ld_trap)
  extra = []
  extra << "--safe-pointers" if safe_on == 1
  extra << "--asan" if asan_on == 1
  extra << "--lto-c" if prof_on == 1 && File.extname(src) == ".c"
  extra << "--long-double=trap" if ld_trap == 1
  extra
end

# --lto-slim (-fno-fat-lto-objects): OUT is an object with the unit's IR and symbols and no code (scripts/pathb-lto-stub.rb);
# the link compiles it, merged with the other units or alone. So this compile is the front end's time only, about a tenth
# of a unit's. Returns whether OUT was written; when not, the caller goes on to the ordinary object with the IR in it.
def lto_slim_object(ir_path, out, tmp, extra, vec)
  payload = lto_payload(ir_path, tmp, extra, "1s")
  return false unless payload
  stub = File.join(tmp, "lto.stub.s")
  helpers = vec ? ["--helpers=#{vec}"] : []
  windows = LTO[:flags].include?("--target=mingw64")
  csky = LTO[:flags].include?("--target=csky")
  helpers << "--target=mingw64" if windows
  helpers << "--target=csky" if csky
  helpers << "--target=macos" if RUBY_PLATFORM.include?("darwin")
  helpers << "--target=arm64" if !windows && !csky && RUBY_PLATFORM.match?(/\A(?:aarch64|arm64).*linux/)
  return false unless system(RUBY, File.join(ROOT, "scripts", "pathb-lto-stub.rb"), "-o", stub, "--payload=#{payload}", *helpers, ir_path)
  if csky
    cpu = LTO[:flags].find { |f| f.start_with?("--csky-cpu=") }.to_s.delete_prefix("--csky-cpu=")
    return system("#{ENV["CSKY_PREFIX"].to_s.empty? ? "csky-elf-" : ENV["CSKY_PREFIX"]}as", "-mcpu=#{cpu.empty? ? "ck803" : cpu}", "-o", out, stub)
  end
  windows ? system("x86_64-w64-mingw32-as", "-o", out, stub) : system("cc", "-c", "-o", out, stub)
end

# macOS (Mach-O): the assembly lines that store the unit's IR, PAYLOAD.gz, at the end of the
# unit's own assembly, as Apple has no objcopy. The linker drops the segment __LLVM from every program and library, and ld -r of two
# or more objects does too.
def lto_macho_sections(payload)
  "\t.section __LLVM,__nfcxx_lto\n\t.incbin \"#{payload}\"\n"
end

# Store the IR in the object OUT. Returns nil, or why it is not stored (the object stays a plain object).
# EXTRA: code options that came from the environment or the source's kind. VEC: the unit's GNU vector helpers (a native
# object, weak hidden functions the IR calls), or nil: they are stored too (.nfcxx.lto.vh), and the link adds them to the
# merged module's object.
def lto_embed(ir_path, out, tmp, extra, vec)
  # (Windows x64: a COFF object, which MinGW's objcopy reads)
  objcopy = LTO[:flags].include?("--target=mingw64") ? "x86_64-w64-mingw32-objcopy" : "objcopy"
  objcopy = "#{ENV["CSKY_PREFIX"].to_s.empty? ? "csky-elf-" : ENV["CSKY_PREFIX"]}objcopy" if LTO[:flags].include?("--target=csky")
  %w[rv32 rv32i rv32f rv32d].each do |t|
    next unless LTO[:flags].include?("--target=#{t}")
    objcopy = "#{PathbRv32.prefix}objcopy"   # (required above: the target's own compile)
  end
  return "#{objcopy} is not on PATH" if !objcopy.include?("/") && ENV["PATH"].to_s.split(":").none? { |d| File.executable?(File.join(d, objcopy)) }
  payload = lto_payload(ir_path, tmp, extra, "1")
  return "gzip failed" unless payload
  payload = payload.delete_suffix(".gz")
  add = ["--add-section", ".nfcxx.lto=#{payload}.gz", "--set-section-flags", ".nfcxx.lto=exclude,readonly"]
  add.push("--add-section", ".nfcxx.lto.vh=#{vec}", "--set-section-flags", ".nfcxx.lto.vh=exclude,readonly") if vec
  system(objcopy, *add, out) ? nil : "objcopy failed"
end

# the first line of a file (empty when there is none): head -1
def first_line(path)
  return "" unless File.file?(path)

  File.read(path).split("\n").first.to_s
end

# basename of the source without its extension: basename "${src%.*}"
def stem_of(src)
  File.basename(src.sub(/\.[^.]*\z/, ""))
end

# The largest input (bytes) a compiled helper is given by default: the environment's VAR, else DEFAULT.
def mrbbc_max(var, default)
  ENV[var].to_s.empty? ? default : ENV[var].to_i
end

# How many processes work on a large unit at once: NFCXX_LTO_JOBS, else the processors.
def unit_jobs
  ENV["NFCXX_LTO_JOBS"].to_s.empty? ? processors : [ENV["NFCXX_LTO_JOBS"].to_i, 1].max
end

# How many parts the code of a large unit is generated in, side by side (scripts/pathb-lto.rb --parts), or 0 on one processor. A
# build runs several compiles at once: fewer parts than a link's module gets, 8, and 16 from 16 processors (sqlite3.c with 32:
# 2.15 s in 8 parts, 1.96 s in 16 for 3% more processor time, and no slower beside 16 busy processes; 24 parts take a fifth
# more processor time).
def unit_parts
  return 0 if ENV["NFCXX_LTO_PARTITIONS"] == "0"

  jobs = ENV["NFCXX_LTO_JOBS"].to_i
  jobs = processors if ENV["NFCXX_LTO_JOBS"].to_s.empty?
  return 0 if jobs < 2

  ENV["NFCXX_LTO_PARTITIONS"].to_s.empty? ? (jobs >= 16 ? 16 : [2 * jobs, 8].min) : ENV["NFCXX_LTO_PARTITIONS"].to_i
end

# The processors this process may use, as Etc.nprocessors, which a compiled build does not have; 0 where it cannot be told.
def processors
  line = File.file?("/proc/self/status") ? File.read("/proc/self/status").split("\n").find { |l| l.start_with?("Cpus_allowed:") } : nil
  count = 0
  line.to_s.delete_prefix("Cpus_allowed:").each_byte do |b|
    d = b >= 97 ? b - 87 : b - 48    # (a hexadecimal digit; the commas and the tab are below "0")
    while d > 0
      count += d % 2
      d /= 2
    end
  end
  count
end

# The processes the borrow checker may use (its --jobs): NFCXX_BORROWCK_JOBS, else the processors that nothing runs on now, at most
# 4, so that a build that keeps the machine busy with compiles gets one for each check. No more than the free memory holds either: one
# process takes up to about 16 times the SIZE of the IR.
def borrowck_jobs(size)
  given = ENV["NFCXX_BORROWCK_JOBS"].to_i
  return given if given > 0
  return 1 unless File.file?("/proc/loadavg")

  running = File.read("/proc/loadavg").split[3].to_i   # ("2/310": the runnable tasks, this one among them)
  fit = 4
  if File.file?("/proc/meminfo") && (free = File.read("/proc/meminfo")[/^MemAvailable:\s+(\d+)/, 1])
    fit = free.to_i * 1024 / (16 * size + 1)
  end
  [[processors - running + 1, 4, fit].min, 1].max
end

# Where the borrow checker keeps what it found of each function (its --cache), or nil: NFCXX_BORROWCK_CACHE=DIR (0: nowhere), else
# in the compile cache's directory when there is one, else in the user's cache directory. A directory for each version of the checker.
BORROWCK_CACHE_DAYS = 14 # a version unused this long is removed from the user's cache directory (not from a directory that was named)

def borrowck_cache(checker)
  dir = ENV["NFCXX_BORROWCK_CACHE"].to_s
  return nil if dir == "0"

  dir = File.join(ENV["NFCXX_CACHE"], "borrowck") if dir.empty? && !ENV["NFCXX_CACHE"].to_s.empty?
  own = dir.empty?
  if own
    # (a relative XDG_CACHE_HOME or HOME would put the cache in whatever directory the compile runs in)
    base = ENV["XDG_CACHE_HOME"].to_s
    base = File.join(ENV["HOME"].to_s, ".cache") unless base.start_with?("/")
    return nil if base == "/.cache" || !base.start_with?("/")

    dir = File.join(base, "nfcxx", "borrowck")
  end
  version = File.join(dir, Digest::SHA256.hexdigest(File.binread(checker))[0, 16])
  FileUtils.mkdir_p(version)
  drop_old_borrowck_caches(dir, version) if own
  version
rescue SystemCallError
  nil
end

# Marks the version VERSION of DIR used, and removes the others that were not used for BORROWCK_CACHE_DAYS days.
def drop_old_borrowck_caches(dir, version)
  now = Time.now
  File.utime(now, now, version)
  Dir.children(dir).each do |name|
    other = File.join(dir, name)
    next unless name.match?(/\A[0-9a-f]{16}\z/) && other != version
    at = File.lstat(other)
    FileUtils.rm_rf(other) if at.directory? && now - at.mtime > BORROWCK_CACHE_DAYS * 86_400
  end
rescue SystemCallError
  nil # (another compile removed it first)
end

# The command of the IR passes on flat arrays (scripts/pathb-ir-flat.rb, docs/notes/pathb-ir-flat.md) for an IR of SIZE bytes: the
# same output as pathb-ir-opt.rb in less time and memory, or status 3 for what it does not have. Its compiled helper at any size,
# else CRuby on the script; nil, for ir_opt_cmd's alone, when NFCXX_PATHB_IR_OPT_BACKEND asks for that one, or when only that
# one is built and would run. NFCXX_PATHB_IR_FLAT_BACKEND=ruby always runs CRuby; =mrbbc always the helper.
def ir_flat_cmd(size)
  return nil unless ["", "auto"].include?(ENV["NFCXX_PATHB_IR_OPT_BACKEND"].to_s)

  exe = NfcxxMrbbc.exe("pathb-ir-flat")
  return [exe] if exe
  return nil if ENV["NFCXX_PATHB_IR_FLAT_BACKEND"] != "ruby" && ir_opt_cmd(size).size == 1

  [RUBY, File.join(ROOT, "scripts", "pathb-ir-flat.rb")]
rescue NfcxxMrbbc::Unavailable => e
  die(e.message)
end

# The largest merged module (bytes of IR) whose passes run as the native helper: NFCXX_IR_OPT_MRBBC_LTO_MAX, else what
# keeps the helper's memory (about 80 bytes for a byte of IR, counted as 120) within a quarter of MemAvailable, and
# 16 MiB where /proc/meminfo does not say.
def lto_helper_max
  return ENV["NFCXX_IR_OPT_MRBBC_LTO_MAX"].to_i unless ENV["NFCXX_IR_OPT_MRBBC_LTO_MAX"].to_s.empty?
  free = mem_available
  free > 0 ? free / 480 : 16 * 1024 * 1024
end

# MemAvailable of /proc/meminfo in bytes, 0 where it is not there
def mem_available
  line = File.file?("/proc/meminfo") ? File.readlines("/proc/meminfo").find { |l| l.start_with?("MemAvailable:") } : nil
  line ? line.split[1].to_i * 1024 : 0
end

# Whether RUBY has YJIT (the scripts enable it themselves, and a helper is then not the faster choice on a large input).
# NFCXX_RUBY_YJIT=0|1 answers without starting it (scripts/pathb-lto.rb sets it for the parts it compiles).
def ruby_yjit?
  return ENV["NFCXX_RUBY_YJIT"] == "1" unless ENV["NFCXX_RUBY_YJIT"].to_s.empty?
  system(RUBY, "-e", "exit(defined?(RubyVM::YJIT) ? 0 : 1)", out: File::NULL, err: File::NULL) == true
end

# The largest unit (bytes of IR) whose passes run as the native helper in an ordinary compile: NFCXX_IR_OPT_MRBBC_MAX when
# it is set. Else 2.5 MiB, below which the helper wins by its start alone, or, where the Ruby has no YJIT, what keeps the
# helper's memory within a sixth of MemAvailable (a build runs several compiles at once): the helper takes about half
# CRuby's time on a large unit (sqlite3.c, 20 MB of IR: 21 s against 41 s) for three to four times its memory.
def unit_helper_max(yjit)
  return ENV["NFCXX_IR_OPT_MRBBC_MAX"].to_i unless ENV["NFCXX_IR_OPT_MRBBC_MAX"].to_s.empty?
  yjit ? 2560 * 1024 : [2560 * 1024, mem_available / 720].max
end

# The command of scripts/pathb-ir-opt.rb for an IR of SIZE bytes (the same arguments, output and status whichever runs):
# - its compiled helper (scripts/nfcxx-mrbbc.rb, pathb-ir-opt) when it is built and fresh and the IR is small enough for
#   the memory the helper takes: unit_helper_max for a unit, lto_helper_max for the merged module of a link (--lto-ir),
#   which is one run and may take a quarter of the free memory. The helper starts in a few milliseconds where CRuby takes
#   about 60, and on large modules it takes about half CRuby's time (an 11.7 MB module: 29 s under CRuby 3.3, 16 s native,
#   15 s under YJIT; SQLite's merged 29 MB: 46 s and 24 s) at about 80 bytes of memory for a byte of IR (1.2 GB against
#   280 MB, 2.3 GB against 730 MB). With YJIT the script enables it itself and only a small IR goes to the helper;
# - else, from 4 MiB of IR, scripts/pathb-ir-opt-par.rb: the same passes with the walks of the pruning and of the
#   inliner's facts on forked workers (sqlite3.c: 32 to 36 s against 41 to 44 s); NFCXX_IR_OPT_JOBS=1 keeps one process;
# - else CRuby on the script.
# NFCXX_PATHB_IR_OPT_BACKEND=ruby always runs CRuby on the script; =mrbbc always the helper, whatever the size (and refuses
# when it is not built and fresh).
def ir_opt_cmd(size)
  ruby = [RUBY, File.join(ROOT, "scripts", "pathb-ir-opt.rb")]
  backend = ENV["NFCXX_PATHB_IR_OPT_BACKEND"].to_s
  return ruby if backend == "ruby"
  helper = backend == "mrbbc" || size <= 2560 * 1024
  unless helper
    yjit = ruby_yjit?
    helper = size <= unit_helper_max(yjit)
    helper ||= LTO[:ir] && !yjit && size <= lto_helper_max
  end
  helper &&= ENV["NFCXX_IR_OPT_MRBBC_MAX"].to_s.empty? || backend == "mrbbc" || LTO[:ir] || size <= ENV["NFCXX_IR_OPT_MRBBC_MAX"].to_i
  exe = helper ? NfcxxMrbbc.exe("pathb-ir-opt") : nil
  return [exe] if exe
  return [RUBY, File.join(ROOT, "scripts", "pathb-ir-opt-par.rb")] if size >= 4 * 1024 * 1024 && ENV["NFCXX_IR_OPT_JOBS"] != "1"
  ruby
rescue NfcxxMrbbc::Unavailable => e
  die(e.message)
end

# The command of scripts/pathb-dump.rb, the front end's stage: its compiled helper (scripts/nfcxx-mrbbc.rb, pathb-dump; the
# same arguments, output and status) when it is built and fresh, else the script. NFCXX_PATHB_DUMP_BACKEND=ruby always runs
# the script; =mrbbc always the helper (and refuses when it is not built and fresh).
def dump_cmd
  exe = NfcxxMrbbc.exe("pathb-dump")
  exe ? [exe] : [File.join(ROOT, "scripts", "pathb-dump.rb")]
rescue NfcxxMrbbc::Unavailable => e
  die(e.message)
end

# The status of scripts/pathb-qbe-emit.rb (the mruby emitter) on ARGS: its compiled helper (scripts/nfcxx-mrbbc.rb,
# pathb-qbe-emit) when it is built and fresh, else the script under CRuby (scripts/mrb.rb). The helper is
# faster at every size (docs/notes/mrbbc-pathb-speed.md). A helper that fails other than by a refusal (status 3) is run
# again as the script. NFCXX_PATHB_QBE_EMIT_BACKEND=ruby always runs the script; =mrbbc always the helper.
def qbe_emit_status(*args, **io)
  script = [File.join(ROOT, "scripts", "mrb.rb"), File.join(ROOT, "scripts", "pathb-qbe-emit.rb")]
  exe = begin
    NfcxxMrbbc.exe("pathb-qbe-emit")
  rescue NfcxxMrbbc::Unavailable => e
    die(e.message)
  end
  return status_of(*script, *args, **io) unless exe
  rc = status_of(exe, *args, **io)
  return rc if rc == 0 || rc == 3 || ENV["NFCXX_PATHB_QBE_EMIT_BACKEND"] == "mrbbc"
  status_of(*script, *args, **io)
end

# The status of scripts/pathb-ssa-build (the SSA route) on ARGS, under TIMEOUT_S, its stderr to ERR, for an IR of SIZE bytes:
# its compiled helper (scripts/nfcxx-mrbbc.rb, pathb-ssa-build; the same arguments, output and status) when it is built and
# fresh and the IR is at most NFCXX_SSA_BUILD_MRBBC_MAX bytes (default 16 MiB; 1 MiB for the merged module of a link,
# whose script runs in parallel), else the script under CRuby. The helper is faster at every size, with a heap 3 times CRuby's, up to
# 34 bytes for a byte of IR (docs/notes/mrbbc-pathb-speed.md, "pathb-ssa-build and the size cutoffs"). A helper that fails other than by the script's
# own outcomes (0, a refusal 3, -mno-sse's 5, a timeout 124) is run again as the script. NFCXX_PATHB_SSA_BUILD_BACKEND=ruby
# always runs the script; =mrbbc always the helper, whatever the size.
def ssa_build_status(timeout_s, args, err, size)
  script = [File.join(ROOT, "scripts", "pathb-ssa-build")]
  # The merged module of a link (--lto-ir) is the one compile of that link, so it may use the machine's processors: the
  # e-graph pass of its functions is shared out among forked workers (scripts/pathb-ssa-parallel.rb, NFCXX_SSA_JOBS; the
  # output is the serial one's). A unit's compile stays serial: a build runs many of them at once.
  script = [RUBY, "-r", File.join(ROOT, "scripts", "pathb-ssa-parallel.rb"), *script] if LTO[:ir] && !LTO[:part] && ENV["NFCXX_SSA_JOBS"] != "1"
  forced = ENV["NFCXX_PATHB_SSA_BUILD_BACKEND"] == "mrbbc"
  limit = mrbbc_max("NFCXX_SSA_BUILD_MRBBC_MAX", script.size > 1 || LTO[:part] ? 1024 * 1024 : 16 * 1024 * 1024)
  exe = begin
    # A part of a module (--lto-part) is a few MB of IR, where the helper takes less time than CRuby, with YJIT too (eight 2 MB
    # parts of mrbbc's C: 0.5 to 1.8 s each against 1.8 to 2.7 s, the same assembly; docs/notes/mrbbc-pathb-speed.md). Up to 16
    # parts run at once, so a part goes to the helper while 120 bytes for a byte of its IR is within a sixteenth of the free
    # memory.
    part = LTO[:part] && ENV["NFCXX_SSA_BUILD_MRBBC_MAX"].to_s.empty? && size <= mem_available / 1920
    NfcxxMrbbc.exe("pathb-ssa-build") if forced || part || size <= limit
  rescue NfcxxMrbbc::Unavailable => e
    die(e.message)
  end
  return tmo_status(timeout_s, *script, *args, err: err) unless exe
  rc = tmo_status(timeout_s, exe, *args, err: err)
  return rc if [0, 3, 5, 98, 124].include?(rc) || forced
  tmo_status(timeout_s, *script, *args, err: err)
end

# Ends the compile when nothing makes assembly for TARGET: tools/pathb-cg, which is built here when it has to be.
def need_codegen(target)
  asked = ENV["NFCXX_PATHB_CODEGEN"].to_s   # (it chose between pathb-cg and QBE)
  why = if !["", "own"].include?(asked) then "NFCXX_PATHB_CODEGEN=#{asked}: tools/pathb-cg is the only code generator, there is no QBE"
        elsif !PATHB_CG_TARGETS.include?(target) then "tools/pathb-cg has no target #{target}"
        elsif !built_tool("pathb-cg", PATHB_CG_SOURCES) then "tools/pathb-cg cannot be built (scripts/pathb-cg.rb; it needs a C++17 compiler)"
        end
  die("pathb-cc: #{why}", 98) if why
end

qbe_target_env = ENV["PATHB_QBE_TARGET"].to_s
qbe_target = qbe_target_env.empty? ? HostSys.qbe_target : qbe_target_env

# The settings (variables are the defaults, flags override)
opts = []
src = ""
out = ""
safe_on = ENV["NFCXX_SAFE_POINTERS"] == "1" ? 1 : 0
asan_on = ENV["NFCXX_PATHB_ASAN"] == "1" ? 1 : 0
prof_on = 0   # --profile
asm_on = 0    # --asm (-S): the assembly is the output
passes = "inline,hoist-pure"   # the default; --ir-opt=LIST changes it (--ir-opt=inline turns hoist-pure off, --ir-opt=none the passes)
optlvl = "-O2"   # -O* (last wins): -O0/-Og keep inline only and take vectorizing off, -O0/-O1/-Og/-Os/-Oz take unrolling off, -O3/-O4 widen the inliner, -Os/-Oz size; --ir-opt=, --vectorize and -funroll= win over it
ir_opt_max = ENV["NFCXX_IR_OPT_MAX"].to_s.empty? ? "268435456" : ENV["NFCXX_IR_OPT_MAX"]
passes_given = 0
pic = []
nopie = []
asopt = []
i386 = 0
regparm = 0
m16 = 0
emitter = ENV["NFCXX_PATHB_EMITTER"].to_s.empty? ? "ssa" : ENV["NFCXX_PATHB_EMITTER"]
nofp = 0
nounwind = 0
nosib = 0
optsize = 0
unroll = nil   # -funroll=N / -fno-unroll-loops: pathb-cg --unroll=N / --no-unroll; nil is the default 4x
schedule = 1   # -fschedule-insns / -fno-schedule-insns: pathb-cg's instruction scheduler
unroll_given = 0
guard = nil   # --stack-protector=strong|all: qbe -G (x86-64 and arm64 Linux)
vectorize = nil
vectorize_given = 0
fsections = 0   # -ffunction-sections, -fdata-sections: pathb-ssa-build --function-sections, --data-sections
dsections = 0
nullfaults = ENV["NFCXX_NULL_FAULTS"] == "0" ? 0 : nil   # --no-null-faults: every null check is a test
assoc = 0   # --vectorize-assoc: float reductions are vectorized (reassociated), qbe -F
avx2 = 0
avx512 = 0
zmm = 0
zmmbw = 0
fma = 0      # --fma (-mfma / -march= with FMA): only contracts with -ffp-contract=fast
contract = 0 # -ffp-contract=fast
math = nil
vec_report = nil
trapchk = 0
trapimp = 0
uchar = 0
openmp = 0        # --openmp: OpenMP (docs/notes/pathb-openmp.md), hosted x86-64 and arm64 Linux
fe_preprocess = 0
borrow_gate = 0   # --borrow-gate
borrow_in = ""    # --borrow-in=FILE, --borrow-out=FILE: see check_beside
borrow_out = ""
proof_gate = 0    # --proof-gate (check with pathb-proof and stop)
proof_on = 0      # --proof (check with pathb-proof before compiling)
proof_opts = []
proof_std = "c++17"
ld_trap = ((ENV["PATHB_LONG_DOUBLE"].to_s.empty? ? ENV["NFCXX_LONG_DOUBLE"].to_s : ENV["PATHB_LONG_DOUBLE"]) == "trap") ? 1 : 0
keep = ENV["PATHB_KEEP"].to_s
timeout_s = ENV["NFCXX_PATHB_TIMEOUT"].to_s.empty? ? "300" : ENV["NFCXX_PATHB_TIMEOUT"]
timeout_given = !ENV["NFCXX_PATHB_TIMEOUT"].to_s.empty?   # an explicit limit is kept for every stage (see the SSA route)
dump_opts = []
csky = 0    # --target=csky: bare-metal CK803
rv32 = nil  # --target=rv32 or rv32i: bare-metal 32-bit RISC-V, with or without the M extension
csky_cpu = "ck803" # --csky-cpu: ck803e has DSP, ck803f an FPU, ck803ef both
csky_fp = "soft"   # --csky-float-abi=softfp: the FPU computes floats, which calls still pass in general registers
mingw = 0   # --target=mingw64: Windows x64 (docs/notes/pathb-windows.md)
debug_on = 0   # -g: a line table (the IR's (loc ...) statements become QBE's dbgloc lines)
ir_count = nil # --profile-ir[=MODE][,STORAGE]: block counters for Ir per line (scripts/pathb-ircount.rb, docs/notes/profile-ir.md)
ir_storage = nil # where the counters live: tls (the default without --pic), global (with --pic), atomic

lto_scan(ARGV)
args = ARGV.dup
while !args.empty?
  x = args.shift
  case x
  when "-o" then out = args.shift.to_s
  when /\A--borrow-in=/ then borrow_in = x.delete_prefix("--borrow-in=")
  when /\A--borrow-out=/ then borrow_out = x.delete_prefix("--borrow-out=")
  when "--borrow-gate" then borrow_gate = 1   # the driver's -fborrowck gate: check, then stop (no object)
  when "--proof-gate" then proof_gate = 1
  when "--proof" then proof_on = 1
  when "--proof-all" then proof_opts << "--all"
  when "--proof-check-nan" then proof_opts << "--check-nan"
  when "--proof-lean-kernel" then proof_opts << "--lean-kernel"
  when /\A--proof-spec=/ then proof_opts << "--spec=#{x.delete_prefix("--proof-spec=")}"
  when "--openmp" then openmp = 1
  when "--fe-preprocess" then fe_preprocess = 1   # the compile cache: the front end's -E output on stdout, nothing else
  when "--safe-pointers" then safe_on = 1
  when "--asan" then asan_on = 1
  when "--profile-ir" then ir_count = "clone"
  when /\A--profile-ir=(?:(clone|cold|gated|always|nop)(?:,(global|tls|atomic))?|(global|tls|atomic))\z/
    ir_count = Regexp.last_match(1) || "clone"
    ir_storage = Regexp.last_match(2) || Regexp.last_match(3)
  when "--profile" then prof_on = 1   # the profiler hooks (docs/notes/profiler.md, "Path B")
  when "-g", /\A-g[0-3]\z/, "-ggdb", /\A-ggdb[0-3]\z/ then debug_on = x != "-g0" && x != "-ggdb0" ? 1 : 0
  when "--no-pie" then nopie = ["--no-pie"]
  when "--i386", "--target=linux_i686" then i386 = 1
  when "--target=mingw64" then mingw = 1
  when "--target=csky" then csky = 1
  when /\A--target=(rv32[ifd]?)\z/ then rv32 = Regexp.last_match(1)
  when /\A--csky-cpu=(ck803e?f?)\z/ then csky_cpu = Regexp.last_match(1)
  when /\A--csky-float-abi=(soft|softfp)\z/ then csky_fp = Regexp.last_match(1)
  when "--regparm=3" then regparm = 1
  when /\A--regparm=/ then die("pathb-cc: #{x}: only -mregparm=3 is supported")
  when "--m16" then m16 = 1
  when "--pic" then pic = ["--pic"]
  when /\A--sanitize=/ then dump_opts << x
  when /\A--dialect=/ then opts << x
  when /\A--diag_/, "-w" then opts << x
  when "--no_rtti", "--no_exceptions", "--short_enums", "--unsigned_bit_fields", "--no_char8_t", "--char8_t", "--cppamp", /\A--pack_alignment=/
    opts << x   # nfcxx -fno-rtti, -fno-exceptions, -fshort-enums, ... (scripts/pathb-options.rb), for pathb-dump
  when "--overflow=trap" then dump_opts << x   # nfcxx -ftrapv
  when /\A--stack-protector=(strong|all)\z/ then guard = Regexp.last_match(1)
  when "--set_flag=reflection" then opts << x   # nfcxx -freflection (docs/notes/reflection.md), for pathb-dump
  when /\A--gnu[-_]version=/ then opts << x
  when /\A--ir-opt=/ then passes = x.delete_prefix("--ir-opt="); passes_given = 1
  when /\A--ir-opt-max=/ then ir_opt_max = x.delete_prefix("--ir-opt-max=")
  when /\A--emitter=/ then emitter = x.delete_prefix("--emitter=")
  when "--long-double=trap" then ld_trap = 1
  when "--trap-checks" then trapchk = 1
  when "--no-fp" then nofp = 1
  when /\A--as-opt=/ then asopt << x.delete_prefix("--as-opt=")
  when "--no-unwind" then nounwind = 1
  when "--no-sibling-calls" then nosib = 1   # -fno-optimize-sibling-calls
  when "--optsize", "-Os", "-Oz" then optsize = 1
  when "-O", "-O0", "-O1", "-O2", "-O3", "-O4", "-Os", "-Og", "-Oz"
    optlvl = x == "-O" ? "-O1" : x
    optsize = 1 if %w[-Os -Oz].include?(optlvl)
    unless passes_given == 1
      passes = case optlvl
               when "-O0" then "inline" # no hoist-pure and no vectorizing; inlining is load-bearing (without it, thread_local in a new thread breaks, cxx-driver)
               when "-Og" then "inline" # inline only, with the tight caps below, no vectorizing
               else "inline,hoist-pure"
               end
    end
    vectorize = 0 if %w[-O0 -Og].include?(optlvl) && vectorize_given != 1
    unroll = 0 if %w[-O0 -O1 -Og -Os -Oz].include?(optlvl) && unroll_given != 1  # unrolling is an -O2+ thing; an explicit -funroll= wins
  when "-fschedule-insns" then schedule = 1   # pathb-cg's instruction scheduler is on by default
  when "-fno-schedule-insns" then schedule = 0
  when "-funroll-loops" then unroll = 4; unroll_given = 1
  when "-fno-unroll-loops" then unroll = 0; unroll_given = 1
  when /\A-funroll=(\d+)\z/ then
    n = Regexp.last_match(1).to_i
    die("pathb-cc: -funroll=#{n}: a power of two 1..16") unless n >= 1 && n <= 16 && (n & (n - 1)).zero?
    unroll = n == 1 ? 0 : n; unroll_given = 1
  when /\A-O/ then die("pathb-cc: #{x}: only -O, -O0, -O1, -O2, -O3, -O4, -Os, -Og, -Oz")
  when "--vectorize" then vectorize = 1; vectorize_given = 1
  when "--no-vectorize" then vectorize = 0; vectorize_given = 1
  when "--asm" then asm_on = 1   # -S: the assembly is the output, not assembled
  when "--vectorize-assoc" then assoc = 1
  when "--null-faults" then nullfaults = nil   # the default where the target has them
  when "--no-null-faults" then nullfaults = 0
  when "--avx2" then avx2 = 1
  when "--avx512" then avx512 = 1
  when "--zmm" then zmm = 1
  when "--zmmbw" then zmmbw = 1
  when "--fma" then fma = 1
  when "-ffp-contract=fast" then contract = 1
  when /\A-ffp-contract=/ then contract = 0
  when "--math=lib", "--math=noerrno" then math = x   # sqrt, fmin, fmax: calls; instructions that set no errno (without one: where no errno is due)
  when /\A--vec-report=(optimized|missed|all)\z/ then vec_report = x
  when "-ffunction-sections" then fsections = 1   # a section per function, per object: the last of the two forms wins
  when "-fno-function-sections" then fsections = 0
  when "-fdata-sections" then dsections = 1
  when "-fno-data-sections" then dsections = 0
  when "-funsigned-char", "-fno-signed-char" then uchar = 1; opts << x
  when "-fsigned-char", "-fno-unsigned-char" then uchar = 0; opts << x
  when "-nostdinc", "-ffreestanding" then trapimp = 1; opts << x
  when "-fshort-wchar" then opts << x
  when "-ftrivial-auto-var-init=zero", "-ftrivial-auto-var-init=pattern", "-ftrivial-auto-var-init=uninitialized" then dump_opts << x
  when "-isystem", "-idirafter" then opts.push(x, args.shift.to_s)
  when /\A-isystem./, /\A-idirafter./ then opts << x
  when /\A--keep=/ then keep = x.delete_prefix("--keep=")
  when "--lto", "--lto-c", "--lto-slim", "--lto-fat", /\A--lto-ir=/, /\A--lto-emit-ir=/, /\A--lto-part=/ then nil   # lto_scan
  when /\A--timeout=/ then timeout_s = x.delete_prefix("--timeout="); timeout_given = true
  when "-I", "-D", "-U" then opts << "#{x}#{args.shift}"
  when "--modules" then opts << "--modules"
  when "--modules_directory", "--create_module_interface" then opts.push(x, args.shift.to_s)
  when /\A--create[-_]pch=/, /\A--use[-_]pch=/, "--pch-verbose", "--pch_verbose" then opts << x
  when "-include" then opts.push("-include", args.shift.to_s)
  when /\A-[IDU]./, /\A-std=(c|gnu)\+\+/, /\A-std=(c|gnu)(89|99|11|17|18|23)\z/,
       "--freestanding", "--eh-runtime", "--cuda"
    proof_std = x.delete_prefix("-std=").sub("gnu", "c") if x.include?("++") && x.start_with?("-std=")
    opts << x
  when /\A-/ then nil
  else src = x
  end
end
src = LTO[:ir] if src.empty? && LTO[:ir]
die("pathb-cc: no input file") if src.empty?

# The 32-bit x86 target: the front end reads it as EDG's linux_i686, QBE's i386 or i386_regparm3, and a 32-bit object
cc32 = []
i386opt = []
if i386 == 1
  die("pathb-cc: --i386 needs the SSA emitter (--emitter=ssa)") unless emitter == "ssa"
  dump_opts.push("--target=linux_i686", "--freestanding")
  cc32 = ["-m32"]
  i386opt = regparm == 0 ? ["--target=i386"] : ["--target=i386_regparm3"]
  i386opt << "--m16" if m16 == 1
  pic = []
else
  die("pathb-cc: --regparm and --m16 need --i386") unless regparm == 0 && m16 == 0
end
out = "#{stem_of(src)}#{asm_on == 1 ? ".s" : ".o"}" if out.empty?
# C-SKY CK803 (docs/notes/pathb-csky.md): the front end's linux_csky target, QBE's csky, and the toolchain's gcc to assemble.
# Plain char is unsigned; C has no unwind tables, as under csky-elf-gcc.
csky_prefix = ENV["CSKY_PREFIX"].to_s.empty? ? "csky-elf-" : ENV["CSKY_PREFIX"]
if csky == 1
  die("pathb-cc: --target=csky needs the SSA emitter (--emitter=ssa)") unless emitter == "ssa"
  die("pathb-cc: --target=csky is a target of its own") if i386 == 1 || mingw == 1
  die("pathb-cc: --target=csky: no --asan, --safe-pointers or --profile") if asan_on == 1 || safe_on == 1 || prof_on == 1
  dump_opts << "--target=csky"
  i386opt = ["--target=csky"]
  die("pathb-cc: --csky-float-abi=softfp needs a CPU with an FPU") if csky_fp == "softfp" && !csky_cpu.end_with?("f")
  # what csky-elf-g++ defines for these on top of the plain CK803's macros
  dsp = csky_cpu.end_with?("803e", "803ef")
  opts.push("-D__CSKY_DSP__=1", "-D__csky_dsp__=1") if dsp
  if csky_fp == "softfp"
    i386opt = ["--target=csky_fpu"]
    opts.push("-U__CSKY_SOFT_FLOAT__", "-U__csky_soft_float__")
    %w[HARD_FLOAT HARD_FLOAT_FPU_SF FPUV2 SOFT_FLOAT_ABI].each { |m| opts.push("-D__CSKY_#{m}__=1", "-D__csky_#{m.downcase}__=1") }
  end
  uchar = 1 unless opts.include?("-fsigned-char") || opts.include?("-fno-unsigned-char")
  nounwind = 1 if File.extname(src) == ".c" || LTO[:c]
  vectorize = 0
  pic = []
  nopie = []
end
# Bare-metal 32-bit RISC-V (docs/notes/pathb-cg.md, "riscv32"): the front end's linux_riscv32 target, pathb-cg's rv32 or rv32i,
# and the toolchain's assembler. Plain char is unsigned; C has no unwind tables, as under gcc.
if rv32
  die("pathb-cc: --target=#{rv32} needs the SSA emitter (--emitter=ssa)") unless emitter == "ssa"
  die("pathb-cc: --target=#{rv32} is a target of its own") if i386 == 1 || mingw == 1 || csky == 1
  die("pathb-cc: --target=#{rv32}: no --asan, --safe-pointers, --profile, --openmp or --stack-protector") if asan_on == 1 || safe_on == 1 || prof_on == 1 || openmp == 1 || !guard.to_s.empty?
  require_relative "pathb-rv32"
  dump_opts << "--target=#{rv32}"
  i386opt = ["--target=#{rv32}"]
  uchar = 1 unless opts.include?("-fsigned-char") || opts.include?("-fno-unsigned-char")
  nounwind = 1 if File.extname(src) == ".c"
  vectorize = 0
  pic = []
  nopie = []
end
# Windows x64 (MinGW-w64, docs/notes/pathb-windows.md): the front end's mingw64 target (LLP64, MinGW's headers), QBE's
# amd64_win, and MinGW's assembler. The loop vectorizer's QBE pass is amd64_sysv only, so it is off.
if mingw == 1
  die("pathb-cc: --target=mingw64 needs the SSA emitter (--emitter=ssa)") unless emitter == "ssa"
  die("pathb-cc: --target=mingw64 is a 64-bit target, not --i386") if i386 == 1
  dump_opts << "--target=mingw64"
  qbe_target = "amd64_win"
  i386opt = ["--target=amd64_win"]
  vectorize = 0
  pic = []
  nopie = []
end

die("pathb-cc: --openmp is for x86-64 and arm64 Linux, not --i386, --target=mingw64 or --target=csky") if openmp == 1 && (i386 == 1 || mingw == 1 || csky == 1)

# run a stage under --timeout (timeout(1) when it is there): its status. CMD may start with an environment Hash (system's).
def tmo_status(timeout_s, *cmd, **io)
  env = cmd.first.is_a?(Hash) ? [cmd.shift] : []
  if timeout_s != "0" && !ENV["PATH"].to_s.split(":").none? { |d| File.executable?(File.join(d, "timeout")) }
    status_of(*env, "timeout", "-k", "5", timeout_s, *cmd, **io)
  else
    status_of(*env, *cmd, **io)
  end
end

# (scripts/pathb-dump.rb's message, before tools/pathb-cg is built for nothing)
if ENV["PATHB_IR"].to_s.empty? && !LTO[:ir] && !File.executable?(ENV["PATHB_CPFE"].to_s.empty? ? File.join(ROOT, "build", "pathb", "cmake", "bin", "cpfe") : ENV["PATHB_CPFE"])
  die("pathb-dump: harness not built; run scripts/setup-pathb.sh")
end

if fe_preprocess == 1
  omp_opt = openmp == 1 ? ["--openmp"] : []
  exit tmo_status(timeout_s, *dump_cmd, "--preprocess", *omp_opt, *dump_opts, *opts, src)
end

# --create-pch=FILE (or NFCXX_PATHB_CREATE_PCH from scripts/nfcxx-pch.rb): front-end only, no IR lowering, borrowck, or codegen.
if ENV["PATHB_IR"].to_s.empty? && !LTO[:ir] && (opts.any? { |o| o.start_with?("--create-pch=", "--create_pch=") } || !ENV["NFCXX_PATHB_CREATE_PCH"].to_s.empty?)
  pch_flag = opts.any? { |o| o.start_with?("--create-pch=", "--create_pch=") } ? [] : ["--create-pch=#{ENV["NFCXX_PATHB_CREATE_PCH"]}"]
  frc = tmo_status(timeout_s, *dump_cmd, "--no-emit", *pch_flag, *dump_opts, *opts, src, out: File::NULL)
  warn("pathb-cc: #{src}: the front end ran over #{timeout_s} s (--timeout) and was stopped") if frc == 124
  exit frc
end

# What makes the assembly (docs/notes/pathb-cg.md); NFCXX_PATHB_IL stops at the IL
need_codegen(qbe_target) unless ENV["NFCXX_PATHB_IL"] == "1"

exit check_beside(out) if %w[1 warn].include?(ENV["NFCXX_BORROWCK"]) && borrow_gate == 0 && proof_gate == 0 && csky == 0 && !rv32 && !LTO[:ir] && ENV["PATHB_IR"].to_s.empty?

tmp = Dir.mktmpdir("pathb-cc")
at_exit { FileUtils.rm_rf(tmp) }
n = stem_of(src)
ir = File.join(tmp, "#{n}.ir")
# The checks of --asan and --safe-pointers are made on the IR as the program wrote it: the inliner is off with them unless --ir-opt asks for it
passes = "none" unless passes_given == 1 || (safe_on == 0 && asan_on == 0)
safe = []
if safe_on == 1
  safe = ["--safe"]
  dump_opts << "--ir-loc"
end
prof = prof_on == 1 ? ["--profile"] : []
# --profile of a C++ unit (any source but a .c file): the SSA route gives the profiled functions their exit hook on unwind
prof_cxx = prof_on == 1 && File.extname(src) != ".c" && !LTO[:c] ? ["--cxx"] : []
asan = []
if asan_on == 1
  asan = ["--asan"]
  dump_opts.push("--ir-loc", "--ir-scopes")
end
die("pathb-cc: --asan and --safe-pointers both replace malloc; use one") unless asan.empty? || safe.empty?
debug_on = 1 if ir_count # the counters' lines come from the line table
debug = []
if debug_on == 1
  debug = ["--debug-lines"]
  dump_opts << "--ir-loc" unless dump_opts.include?("--ir-loc")
end
ubsan_on = dump_opts.any? { |x| x.start_with?("--sanitize=") }
debug += ["--ubsan"] if ubsan_on && emitter == "ssa" && i386 == 0 && csky == 0 && !rv32 # (the other emitter reads the locations)

# The GNU vector helpers the front end writes (docs/notes/pathb-vectors.md), compiled and linked into the object below
vec_list = File.join(tmp, "#{n}.vh")
# (the front end's environment, not ENV, which a compiled build cannot change: the front end is the one that reads it)
vec_env = { "NFCXX_IR_VEC_HELPERS" => vec_list }
vec_obj = nil
if proof_gate == 1 || proof_on == 1
  contract_hdr = File.join(ROOT, "lib", "proof_cpp_contract.h")
  opts.push("-include", contract_hdr) if File.file?(contract_hdr)
end

if LTO[:ir]
  FileUtils.cp(LTO[:ir], ir)   # the merged module of a link: no front end, then the passes as on a unit
elsif ENV["PATHB_IR"].to_s.empty?
  dump_opts << "--ir-noinline" if emitter == "ssa"   # the SSA route's inliner honours noinline
  # where a local with no initializer starts anew (be/nfcxx_ir.c ir_decl_fresh). NFCXX_IR_FRESH=0: no such facts. (Not for the borrow
  # check, whose own facts say so.)
  dump_opts << "--ir-fresh" if emitter == "ssa" && asan_on == 0 && safe_on == 0 && proof_gate == 0 && borrow_gate == 0 && proof_on == 0 && ENV["NFCXX_IR_FRESH"] != "0"
  if proof_gate == 0 && borrow_gate == 0
    omp_opt = openmp == 1 ? ["--openmp"] : []
    # (with --openmp the check sees the program without it, so it is another parse)
    shared_opt = borrow_out.empty? || openmp == 1 ? [] : ["--borrow-out=#{borrow_out}"]
    frc = tmo_status(timeout_s, vec_env, *dump_cmd, "--ir", *shared_opt, *omp_opt, *dump_opts, *opts, src, out: ir)
    warn("pathb-cc: #{src}: the front end ran over #{timeout_s} s (--timeout) and was stopped") if frc == 124
    exit frc unless frc == 0
    if openmp == 1   # the code that other threads run becomes functions of its own, before anything else reads the IR
      omp_ir = File.join(tmp, "#{n}.omp.ir")
      orc = status_of(RUBY, File.join(ROOT, "scripts", "pathb-omp.rb"), ir, out: omp_ir)
      die("pathb-cc: #{src}: OpenMP: the outlining pass failed (status #{orc})", 1) unless orc == 0
      FileUtils.mv(omp_ir, ir)
    end
    if File.size?(vec_list)
      # (for another machine's Linux, PATHB_QBE_TARGET, its GNU C++: the helpers are that machine's code)
      vec_cross = qbe_target == HostSys.qbe_target ? nil : { "arm64" => "aarch64-linux-gnu-g++", "rv64" => "riscv64-linux-gnu-g++" }[qbe_target]
      vec_cxx = csky == 1 ? "#{csky_prefix}g++" : rv32 ? "#{PathbRv32.prefix}g++" : mingw == 1 ? "x86_64-w64-mingw32-g++" : vec_cross || "c++"
      vec_obj, vec_why = PathbVecHelpers.build(vec_list, tmp, vec_cxx)
      if vec_why
        warn("pathb-cc: #{src}: #{vec_why}")
        unless keep.empty?
          FileUtils.mkdir_p(keep)
          [vec_list, File.join(tmp, "vh.cc")].each { |f| FileUtils.cp(f, keep) if File.file?(f) }
        end
        exit 3
      end
    end
  end
else
  FileUtils.cp(ENV["PATHB_IR"], ir)   # a given IR file (tests run the emitters without the harness)
end

# --borrow-gate (the driver's -fborrowck, docs/notes/pathb-borrowck.md): the local borrow checker on the IR the front end
# writes with the borrow facts, then stop without an object. It runs beside the Path B
# compile (check_beside), and a lifetime error ends the build; the compile itself is unchanged. The checker runs in the mode the tally
# measures (inferred loan ends and summaries, the runtime, libc, string, heap, stdio, container and stdlib effects, emitted functions only). Exit 1: a lifetime
# error or malformed IR from the front end. Exit 0: the checks passed, or the construct is refused (a note: outside the
# checked subset, so it is built unchecked).
if borrow_gate == 1
  # -fborrowck=warn: a lifetime error is a warning, and what was not checked is not named (NFCXX_BORROWCK_NOTES=1 names it)
  warn_only = ENV["NFCXX_BORROWCK"] == "warn"
  not_checked = lambda do |why|
    warn("pathb-cc: #{src}: borrow check not run: #{why}") if !warn_only || ENV["NFCXX_BORROWCK_NOTES"] == "1"
  end
  bir = File.join(tmp, "#{n}.borrow.ir")
  said = File.join(tmp, "borrow.err")   # (its warnings are the compile's, which prints them)
  shared = borrow_ir_from(borrow_in)
  bir = borrow_in if shared
  brc = shared ? 0 : tmo_status(timeout_s, *dump_cmd, "--ir", "--borrow", "--ir-loc", *dump_opts, *opts, src, out: bir, err: said)
  if brc == 124
    not_checked.call("the front end ran over #{timeout_s} s (--timeout) and was stopped")
    exit 0
  end
  if brc != 0
    # A program that the front end does not take without the facts either is the compile's to report, or to build with gcc.
    frc = tmo_status(timeout_s, *dump_cmd, "--ir", *dump_opts, *opts, src, out: File::NULL, err: File::NULL)
    if frc != 0
      not_checked.call("the front end failed (status #{frc})")
      exit 0
    end
    $stderr.write(File.read(said))
  end
  die("pathb-cc: #{src}: borrow check: the front end with the borrow facts failed (status #{brc})", 1) unless brc == 0
  checker_out = File.join(tmp, "borrowck.out")
  # The checker's native build is started here when scripts/mrb.rb would start it (its default mode, where NfcxxMrbbc.mrb_exe
  # asks NfcxxMrbbc.exe for this checkout's own script): that launcher is a Ruby start of its own, which was half of the
  # check's time for a small unit. Anything else (NFCXX_MRB_BACKEND, $MRB, a build that is asked for and is not there) is
  # the launcher's to run or to refuse.
  checker_script = File.join(ROOT, "scripts", "pathb-borrowck.rb")
  checker_exe = begin
    ENV["MRB"].to_s.empty? && ["", "auto"].include?(ENV["NFCXX_MRB_BACKEND"].to_s) ? NfcxxMrbbc.exe("pathb-borrowck") : nil
  rescue NfcxxMrbbc::Unavailable
    nil
  end
  checker = [*(checker_exe ? [checker_exe] : [File.join(ROOT, "scripts", "mrb.rb"), checker_script]),
             "--infer-loan-ends", "--infer-summaries",
             "--effects", File.join(ROOT, "scripts", "pathb-runtime.effects"),
             "--effects", File.join(ROOT, "scripts", "pathb-libc.effects"),
             "--effects", File.join(ROOT, "scripts", "pathb-string.effects"),
             "--effects", File.join(ROOT, "scripts", "pathb-heap.effects"),
             "--effects", File.join(ROOT, "scripts", "pathb-containers.effects"),
             "--effects", File.join(ROOT, "scripts", "pathb-stdlib.effects"),
             "--effects", File.join(ROOT, "scripts", "pathb-stdio.effects"),
             "--effects", File.join(ROOT, "scripts", "pathb-sqlite.effects"),
             "--emitted-only", bir]
  opts_at = checker_exe ? 1 : 2
  checker.insert(opts_at, "--heap-use")
  checker.insert(opts_at, "--jobs", borrowck_jobs(File.size(bir)).to_s)
  kept = borrowck_cache(checker_script)
  checker.insert(opts_at, "--cache", kept) if kept
  # (off unless asked for: it saves little, and a question HeapUse's kept walks did not record would hide an error)
  checker.insert(opts_at, "--cache-heap") if kept && ENV["NFCXX_BORROWCK_HEAP_CACHE"] == "1"
  # -fborrowck-init: a local that may be uninitialized where it is read is an error too, not only one that is on every path
  checker.insert(opts_at, "--lenient-init") unless ENV["NFCXX_BORROWCK_INIT"] == "1"
  # A call without a contract is taken as opaque, and the rest of the function is checked. NFCXX_BORROWCK_ASSUME=0: such a function is
  # refused, and named (what the checker's own census does).
  # (An empty std::optional read is not refused either: pathb-optional.effects.)
  unless ENV["NFCXX_BORROWCK_ASSUME"] == "0"
    checker.insert(opts_at, "--assume-calls", "--effects", File.join(ROOT, "scripts", "pathb-optional.effects"))
  end
  checker_err = File.join(tmp, "borrowck.err")
  began = Time.now
  crc = tmo_status(timeout_s, *checker, out: checker_out, err: checker_err)
  # CRuby runs the checker 2 to 3 times as long as its native build, which nothing makes on its own: said where that cost something
  # (NFCXX_BORROWCK_NOTES=1: wherever it happens).
  cruby = ENV["NFCXX_MRB_BACKEND"].to_s != "ruby" && ENV["NFCXX_PATHB_BORROWCK_BACKEND"].to_s != "ruby" && ENV["MRB"].to_s.empty?
  if cruby && (ENV["NFCXX_BORROWCK_NOTES"] == "1" || (!warn_only && Time.now - began >= 10))
    native = begin
      checker_exe || NfcxxMrbbc.exe("pathb-borrowck")   # (mrb_exe's answer for this script, without its File.identical?, which the compiled driver lacks)
    rescue NfcxxMrbbc::Unavailable
      nil
    end
    warn("pathb-cc: #{src}: borrow check ran under CRuby, which is slower: run scripts/setup-mrbbc-scripts.rb --script=pathb-borrowck") unless native
  end
  if crc == 124
    not_checked.call("the checker ran over #{timeout_s} s (--timeout) and was stopped")
    exit 0
  end
  if crc == 137   # (SIGKILL: the kernel's, for lack of memory)
    not_checked.call("the checker was killed, for lack of memory perhaps")
    exit 0
  end
  report = [checker_err, checker_out].map { |f| File.file?(f) ? File.read(f) : "" }.join
  report = report.lines.reject { |l| l.start_with?("inferred:") }.join
  # [[nfcxx::unchecked]] functions are named on standard error, whatever the verdict
  report.lines.select { |l| l.start_with?("unchecked:") }.each { |l| warn("pathb-cc: #{src}: #{l.strip}") }
  partly, details = report.lines.reject { |l| l.start_with?("unchecked:") }.partition { |l| l.start_with?("partly checked:") }
  report = report.lines.reject { |l| l.start_with?("partly checked:") }.join
  partly.each { |l| warn("pathb-cc: #{src}: borrow check #{l.strip}") } if !warn_only || ENV["NFCXX_BORROWCK_NOTES"] == "1"
  if warn_only
    unless crc == 1
      not_checked.call("status #{crc}: #{details.first.to_s.strip}")
      exit 0
    end
    $stderr.write("pathb-cc: #{src}: warning: borrow check:\n#{details.join}")
    exit 0
  end
  case crc
  when 0
    exit 0
  when 3
    warn("pathb-cc: #{src}: borrow check not run (refused): #{details.first.to_s.strip}")
    exit 0
  when 1, 2
    label = crc == 1 ? "error" : "malformed IR from the front end"
    $stderr.write("pathb-cc: #{src}: borrow check #{label}:\n#{report}")
    exit 1
  else
    die("pathb-cc: #{src}: borrow check: the checker failed (status #{crc})", 1)
  end
end

if proof_gate == 1 || proof_on == 1
  pir = File.join(tmp, "#{n}.proof.ir")
  prc = tmo_status(timeout_s, *dump_cmd, "--ir", "--proof", *dump_opts, *opts, src, out: pir)
  die("pathb-cc: #{src}: proof check: the front end failed (status #{prc})", 1) unless prc == 0
  spec_path = src.sub(/\.[^.]*\z/, ".proof")
  spec_args = !proof_opts.any? { |o| o.start_with?("--spec=") } && File.file?(spec_path) ? ["--spec=#{spec_path}"] : []
  prover_out = File.join(tmp, "proof.out")
  prover = [File.join(ROOT, "scripts", "pathb-proof"), "--ir-file", "--std=#{proof_std}", *spec_args, *proof_opts, pir]
  vrc = status_of(*prover, out: prover_out, err: [:child, :out])
  report = File.file?(prover_out) ? File.read(prover_out) : ""
  if vrc != 0
    $stderr.write("pathb-cc: #{src}: proof check failed:\n#{report}")
    exit vrc
  end
  exit 0 if proof_gate == 1
end

# -funsigned-char: the IR's plain char is renamed unsigned_char, outside the quoted names and strings. arm64 Linux: plain char is
# unsigned by the ABI (the front end folds constants that way already), unless -fsigned-char. An IR file that is given says what
# it means: a merged module (--lto-ir) has units of both kinds.
if qbe_target == "arm64" && RUBY_PLATFORM.match?(/\A(?:aarch64|arm64).*linux/) && i386 == 0 && !LTO[:ir] && ENV["PATHB_IR"].to_s.empty? &&
   !(opts.include?("-fsigned-char") || opts.include?("-fno-unsigned-char"))
  uchar = 1
end
if uchar == 1
  text = File.read(ir)
  text = text.gsub(/"(?:[^"\\]|\\.)*"|(?<![\w:.$&%@])char(?!\w)/) { |m| m == "char" ? "unsigned_char" : m }
  File.write(ir, text)
end

# (arm64 ELF: on an arm64 host only, whose cc and objcopy the object takes)
lto_elf = RUBY_PLATFORM.include?("linux") && (qbe_target == "amd64_sysv" || (qbe_target == "arm64" && RUBY_PLATFORM.match?(/\A(?:aarch64|arm64)/)))
lto_macho = qbe_target == "arm64_apple" && RUBY_PLATFORM.include?("darwin") && mingw == 0 && csky == 0 && i386 == 0
# --lto --lto-slim: the object is the IR and the unit's symbols, and the compile ends here. Where the IR cannot be stored (the
# cases of --lto below), or the caller wants the assembly kept, the unit is compiled as usual.
if LTO[:on] && LTO[:slim] && !LTO[:ir] && !LTO[:off] && !rv32 && keep.empty? && ENV["PATHB_IR"].to_s.empty? && ENV["NFCXX_PATHB_IL"] != "1" &&
   i386 == 0 && (lto_macho || lto_elf || ((mingw == 1 || csky == 1) && RUBY_PLATFORM.include?("linux")))
  exit 0 if lto_slim_object(ir, out, tmp, lto_extra(safe_on, asan_on, prof_on, src, ld_trap), vec_obj)
end

# the host's uname -s and -m, read once
uname_s = HostSys.uname("-s")
uname_m = HostSys.uname("-m")
# Whether the code of a large unit is generated in parts, and the least function text of such a unit (see "A large unit" below)
parts_min = mrbbc_max("NFCXX_PARTS_MIN_IR", 1024 * 1024)
in_parts = parts_min > 0 && emitter == "ssa" && (!LTO[:ir] || File.exist?("#{LTO[:ir]}.imported")) && !LTO[:part] && csky == 0 && !rv32 && mingw == 0 && i386 == 0 && asm_on == 0 &&
           ENV["NFCXX_PATHB_IL"] != "1" && keep.empty? && ir_count.nil? && asan_on == 0 && safe_on == 0 && prof_on == 0 &&
           ENV["NFCXX_GCC"].to_s.empty? && lto_elf
cut = 0   # the number of parts that the IR passes wrote themselves (tmp/parts/u.p0.ir ...), in place of the module
cutter = []   # the options that asked the passes for them
flat = nil
merge = nil
irpasses = nil

# The IR-to-IR passes (scripts/pathb-ir-flat.rb, and scripts/pathb-ir-opt.rb for what that does not take): inline and hoist-pure (memoised pure calls in loops) by default; IR over
# --ir-opt-max is not optimized
raw = 0
# -flto=thin: the unit has copies of other units' functions for the inliner (scripts/pathb-lto-thin.rb), which go after it
thin_drop = LTO[:ir] && File.size?("#{LTO[:ir]}.imported") ? "--drop-imported=#{LTO[:ir]}.imported" : nil
# PATHB_DROP_LIST=FILE: functions another unit defines, one name a line: inlined here as usual, then dropped, as thin LTO's copies are
# (scripts/shared-instantiation.rb, the cost of a cross-file claim table)
thin_drop ||= "--drop-imported=#{ENV["PATHB_DROP_LIST"]}" if File.size?(ENV["PATHB_DROP_LIST"].to_s)
if thin_drop && (passes.empty? || passes == "none" || passes == "off")
  # no passes: the copies go all the same
  plain_ir = File.join(tmp, "#{n}.plain.ir")
  if status_of(RUBY, File.join(ROOT, "scripts", "pathb-ir-opt.rb"), thin_drop, ir, out: plain_ir, err: File::NULL).zero?
    FileUtils.mv(plain_ir, ir)
  end
elsif !passes.empty? && passes != "none" && passes != "off" && (ENV["PATHB_IR"].to_s.empty? || ENV["PATHB_IR_PASSES"] == "1")
  # (PATHB_IR_PASSES=1: a given IR file goes through the passes too, so that scripts/shared-instantiation.rb times the same back end)
  size = File.size(ir)
  if size > ir_opt_max.to_i
    warn("pathb-cc: #{src}: IR is #{size} bytes, over --ir-opt-max: not optimized")
  else
    irpasses = []
    passes.split(",").each do |p|
      irpasses << "--#{p}"
      irpasses = ["--prune-unused", "--strip-leaf-eh", *irpasses] if p == "inline"
    end

    # the inlined bodies bracket their slots with scope facts (the SSA emitter shares the slots), unless the checks keep every slot
    irpasses << "--scope-facts" if emitter == "ssa" && asan_on == 0 && safe_on == 0 && passes.include?("inline")
    # A caller over this many IR nodes takes in no more copies (pathb-ir-opt --max-caller): on Lean's generated C one function
    # grew from 3.4 MB to 14.9 MB of IR by inlining, and the SSA stage took 128 s on it, against 19 s with the cap. Smaller
    # functions are inlined as before. NFCXX_INLINE_MAX_CALLER=0 turns the cap off.
    irpasses << "--max-caller=#{ENV.fetch("NFCXX_INLINE_MAX_CALLER", "30000")}" if passes.include?("inline")
    # A caller over this many nodes takes only tiny callees (pathb-ir-opt --big-caller). NFCXX_INLINE_BIG_CALLER=0: no rule.
    irpasses << "--big-caller=#{ENV.fetch("NFCXX_INLINE_BIG_CALLER", "6000")}" if passes.include?("inline")
    # Past 1.2 times its size a unit takes in no more ordinary functions (C++ inline functions and templates have the whole budget):
    # SQLite's code is a quarter smaller and runs 0.6% more instructions, Lua's an eighth smaller and as fast. Not a link's
    # merged module, whose cross-unit calls are what it is made for. NFCXX_INLINE_PLAIN_GROWTH=0: one budget for all.
    if passes.include?("inline") && !LTO[:ir]
      irpasses << "--max-plain-growth=#{ENV.fetch("NFCXX_INLINE_PLAIN_GROWTH", "1.2")}"
    end
    # the -O level's inliner caps (pathb-ir-opt --max-callee/--max-growth), unless --ir-opt= set the passes; the csky caps below come later and win
    if passes_given != 1 && passes.include?("inline")
      irpasses.concat(case optlvl
                      when "-Og" then ["--max-callee=40", "--max-growth=1.0"]
                      when "-O1" then ["--max-callee=80", "--max-growth=1.2"]
                      when "-O3", "-O4" then ["--max-callee=300", "--max-growth=3.0"]
                      when "-Os", "-Oz" then ["--max-callee=80", "--max-growth=1.0"]
                      else []
                      end)
    end
    irpasses << "--shrink-eh-frames" if passes.include?("inline")
    irpasses << thin_drop if thin_drop
    # a link's merged module: the growth budget is each unit's own (NFCXX_LTO_UNIT_BUDGETS=0: one for the module)
    irpasses << "--unit-budgets=#{LTO[:ir]}.units" if LTO[:ir] && passes.include?("inline") && File.file?("#{LTO[:ir]}.units") &&
                                                      ENV["NFCXX_LTO_UNIT_BUDGETS"] != "0"
    # csky: code is what a microcontroller is short of; the inliner's usual limits grow the engine's C++ by a sixth
    irpasses << "--max-callee=40" << "--max-growth=1.0" if passes.include?("inline") && csky == 1
    # ... and a link's merged module has many more calls of tiny functions to take in (Lua: 0.5% over the plain link with 16,
    # 0.9% under it with 8, and no more instructions run)
    irpasses << "--max-tiny=8" if passes.include?("inline") && csky == 1 && LTO[:ir]
    # ... or NFCXX_CSKY_INLINE's options instead (a later option wins): a unit built for speed rather than size
    irpasses.concat(ENV.fetch("NFCXX_CSKY_INLINE", "").split) if passes.include?("inline") && csky == 1
    raw_ir = "#{ir}.raw"
    FileUtils.cp(ir, raw_ir)
    raw = 1
    opt_ir = File.join(tmp, "#{n}.opt.ir")
    opt_err = File.join(tmp, "#{n}.opt.err")
    flat = ir_flat_cmd(size)
    # Functions that are the same but for the types their pointers point to (a vector of A* and one of B*) become one: a pass of
    # pathb-ir-flat.rb only, so what goes to pathb-ir-opt.rb keeps the copies. With -g too, as -g must
    # not change the code (a debugger or a trace can then name another instance, as with gcc's -fipa-icf). Not where a function's name
    # says more than where to jump: --profile, and the checks of --asan and --safe-pointers.
    # NFCXX_MERGE_FUNCTIONS=0 turns it off.
    merge = passes.include?("inline") && emitter == "ssa" && asan_on == 0 && safe_on == 0 && prof_on == 0 &&
            ENV["NFCXX_MERGE_FUNCTIONS"] != "0" ? ["--merge-functions"] : []
    # a unit that can be large enough is cut by the passes themselves, as they have it read (the module is not written then)
    if flat && in_parts && LTO[:emit].nil? && size >= parts_min / 4 && (parts = unit_parts) > 1
      FileUtils.mkdir_p(File.join(tmp, "parts"))
      cutter = ["--parts=#{parts}", "--min-total=#{parts_min}", "--prefix=#{File.join(tmp, "parts", "u.p")}"]
      cutter << "--min=#{ENV["NFCXX_LTO_PART_MIN"]}" unless ENV["NFCXX_LTO_PART_MIN"].to_s.empty?
      # (the parts' text is written by as many processes as the parts are compiled by)
      cutter << "--jobs=#{unit_jobs}"
    end
    st = flat ? status_of(*flat, *merge, *irpasses, *cutter, ir, out: opt_ir, err: opt_err) : 3
    counted = File.join(tmp, "parts", "u.p.count")
    cut = File.read(counted).to_i if st.zero? && !cutter.empty? && File.file?(counted)
    cutter = [] unless st.zero?
    unless st.zero?   # a part it does not have, or a helper out of memory: the passes on nested arrays decide
      cmd = ir_opt_cmd(size)
      st = status_of(*cmd, *irpasses, ir, out: opt_ir, err: opt_err)
    end
    # the compiled helper failed (a construct its runtime does not lower): the Ruby script decides, as without the helper
    # (so does the script alone when the forked runner fails)
    if st != 0 && cmd && cmd[1] != File.join(ROOT, "scripts", "pathb-ir-opt.rb") && ENV["NFCXX_PATHB_IR_OPT_BACKEND"] != "mrbbc"
      st = status_of(RUBY, File.join(ROOT, "scripts", "pathb-ir-opt.rb"), *irpasses, ir, out: opt_ir, err: opt_err)
    end
    if st.zero?
      FileUtils.mv(opt_ir, ir)
    else
      FileUtils.cp(raw_ir, ir)
      warn("pathb-cc: #{src}: the IR passes refused the unit, not optimized")
    end
  end
end

# --lto-emit-ir=FILE (with --lto-ir): the module after the IR passes is the output, and the compile ends here. The link step
# cuts it into parts (scripts/pathb-lto-split.rb) and compiles each with --lto-ir=PART --ir-opt=none --lto-part=PREFIX.
if LTO[:emit]
  FileUtils.cp(ir, LTO[:emit])
  exit 0
end

ldopt = ld_trap == 0 ? [] : ["--long-double=trap"]
# --lto-part=PREFIX: a part of a module. The emitter keeps every definition (another part may name it), and its nothrow
# analysis is the whole module's (pathb-ssa-build --nothrow-exchange).
ldopt.push("--no-prune", "--nothrow-exchange=#{LTO[:part]}") if LTO[:part]
ldopt << "--no-fp" if nofp != 0
ldopt << "--no-unwind" if nounwind != 0
# (QBE makes tail calls on amd64_sysv only: elsewhere, and in the mruby emitter's debug route, there is nothing to turn off)
ldopt << "--no-sibling-calls" if nosib != 0 && emitter == "ssa"
ldopt << "--optsize" if optsize != 0 && emitter == "ssa"
if !unroll.nil? && emitter == "ssa"
  ldopt << (unroll == 0 ? "--no-unroll" : "--unroll=#{unroll}")
end
ldopt << "--no-schedule" if schedule == 0 && emitter == "ssa"
# The loop vectorizer is on by default where its QBE pass exists: the SSA emitter on amd64 Linux (amd64_sysv only).
# --no-vectorize (driver: -fno-tree-vectorize) turns it off.
if vectorize.nil?
  vectorize = emitter == "ssa" && uname_s == "Linux" && uname_m == "x86_64" ? 1 : 0
end
ldopt << "--vectorize" if vectorize != 0
# (options of the vectorizer, which say nothing where there is none)
ldopt << "--vectorize-assoc" if assoc != 0 && vectorize != 0
if guard
  die("pathb-cc: --stack-protector needs the SSA emitter on x86-64 or arm64 Linux") unless emitter == "ssa" && %w[amd64_sysv arm64].include?(qbe_target) && i386 == 0 && mingw == 0 && csky == 0
  ldopt << "--stack-protector=#{guard}"
end
ldopt << "--avx2" if avx2 != 0 && vectorize != 0
ldopt << "--avx512" if avx512 != 0 && vectorize != 0
ldopt << "--zmm" if zmm != 0 && vectorize != 0
ldopt << "--zmmbw" if zmmbw != 0 && vectorize != 0
ldopt << "--fma" if fma != 0 && contract != 0 && emitter == "ssa"
math = "--math=lib" if opts.include?("-ffreestanding")
ldopt << math if math && emitter == "ssa"
ldopt << vec_report if vec_report && vectorize != 0
# ELF only (Mach-O's linker drops by symbol, and csky's QBE target already has a section for each); the mruby emitter has no such mode
if emitter == "ssa" && uname_s == "Linux" && qbe_target != "amd64_win"
  ldopt << "--function-sections" if fsections != 0
  ldopt << "--data-sections" if dsections != 0
end
trapimp = 1 if nofp != 0
# --trap-checks is added when asked, or when the free-standing checks need it (the SSA emitter has the mode)
ldopt << "--trap-checks" if trapchk == 1 || (trapimp == 1 && emitter == "ssa")
# A null check right before an access through the pointer is left to the processor (qbe -N): page 0 is not mapped in a Linux
# process. Not for a unit without an operating system (its checks are trap instructions), not next to the checks that report an
# error, and not in a Rust build that keeps functions' assembly between builds (its keys do not have the option).
if nullfaults.nil? && emitter == "ssa" && uname_s == "Linux" && uname_m == "x86_64" && qbe_target == "amd64_sysv" && i386 == 0 &&
   mingw == 0 && csky == 0 && !rv32 && m16 == 0 && asan_on == 0 && safe_on == 0 && !ubsan_on && !ldopt.include?("--trap-checks") && ENV["NFCXX_ASM_CACHE"].to_s.empty?
  ldopt << "--null-faults"
end
if nofp == 1 || nounwind == 1 || trapchk == 1 || vectorize == 1
  die("pathb-cc: --no-fp, --no-unwind, --trap-checks and --vectorize need the SSA emitter (--emitter=ssa)") unless emitter == "ssa"
end
# The mruby emitter only: on Darwin and arm64 an extern data object is read through the GOT
emitopt = []
emitopt << "--extern-data-got" if uname_s == "Darwin" || %w[aarch64 arm64].include?(uname_m)
x87 = ENV["PATHB_X87_TARGET"].to_s.empty? ? uname_m : ENV["PATHB_X87_TARGET"]
emitopt << "--x87-target=#{x87}"
unless %w[ssa mruby].include?(emitter)
  die("pathb-cc: --emitter (NFCXX_PATHB_EMITTER) must be ssa or mruby, not '#{emitter}'")
end
die("pathb-cc: --asan needs the SSA emitter (--emitter=ssa)") unless asan.empty? || emitter == "ssa"

rc = 0
emit_err = File.join(tmp, "#{n}.emit")
s_path = File.join(tmp, "#{n}.s")
# NFCXX_PATHB_IL=1: the output (-o) is the unit's QBE IL, not an object: no QBE, no assembler (lib/eval's jit route, which
# compiles the IL in process; docs/notes/eval.md). The SSA emitter only. The object of the GNU vector helpers is a comment of the IL.
il_only = ENV["NFCXX_PATHB_IL"] == "1"
if il_only
  die("pathb-cc: NFCXX_PATHB_IL needs the SSA emitter (--emitter=ssa)") unless emitter == "ssa"
  ldopt.delete("--vectorize")   # QBE's own pass: nothing in the IL
  ldopt.delete("--vectorize-assoc")
  ldopt.delete("--avx2")
  ldopt.delete("--avx512")
  ldopt.delete("--zmm")
  ldopt.delete("--zmmbw")
  ldopt.delete("--fma")
  ldopt.delete(math)
  ldopt.delete(vec_report)
  ldopt.delete("--null-faults")
  ldopt.delete("--stack-protector=#{guard}")
  ldopt.delete("--function-sections")   # applied to the IL on its way to QBE
  ldopt.delete("--data-sections")
  ldopt.delete("--no-unroll")
  ldopt.reject! { |f| f.start_with?("--unroll=") }
end
il_opts = il_only ? ["--il=#{out}", "--il-only"] : []
ssa_args = ["-o", s_path, *il_opts, *i386opt, *pic, *nopie, *ldopt, *safe, *asan, *prof, *prof_cxx, *debug, ir]
# A large unit: its code is generated in parts, side by side (docs/notes/pathb-lto.md, "Partitions"; scripts/pathb-lto.rb
# --parts), as a link's merged module is. On sqlite3.c, 30 MB of IR after the passes, the SSA stage and QBE are two thirds of
# the compile on one processor. From NFCXX_PARTS_MIN_IR bytes of function text after the passes (default 1 MiB; 0: never; the
# splitter measures it without -g's locations, so the file's size here is only the first test), x86-64 Linux, and not where
# the code or the output is not per function (the sanitizers, the profilers, a kept assembly). When it is not done, the unit
# goes on as below.
# (A unit of a -flto=thin link, --lto-ir with its .imported list, is a unit like any other here; a merged module is cut
# by the link step itself.)
if in_parts && (cut > 1 || (cutter.empty? && File.size(ir) >= parts_min))
  # (--disable-gems: the script needs none, and RubyGems is half of its start, 20 ms)
  LTO[:parted] = system(RUBY, "--disable-gems", File.join(ROOT, "scripts", "pathb-lto.rb"), "--parts=#{ir}", "--obj=#{out}", "--dir=#{File.join(tmp, "parts")}", *(cut > 1 ? ["--cut=#{cut}"] : []),
                        "--", *(LTO[:flags] + lto_extra(safe_on, asan_on, prof_on, src, ld_trap)).uniq) == true
end
if cut > 1 && !LTO[:parted]   # a part did not compile: the unit whole, whose IR the passes have not written yet
  unless status_of(*flat, *merge, *irpasses, "#{ir}.raw", out: ir, err: File::NULL).zero?
    FileUtils.cp("#{ir}.raw", ir)
    warn("pathb-cc: #{src}: the IR passes refused the unit, not optimized")
  end
end
# The SSA route's budget grows with the IR it is given: QBE with the default loop vectorizer takes about 23 s per MB of IL (a
# 17 MB unit, one large function of Lean's generated C, took 390 s), and the budget allows 40 s per MB, so a loaded machine still
# fits. Only the default limit grows; an explicit --timeout or NFCXX_PATHB_TIMEOUT stands for every stage.
ssa_timeout = timeout_given || timeout_s == "0" ? timeout_s : [timeout_s.to_i, (File.size(ir) / 25_000.0).ceil].max.to_s
direct_obj_target = rv32 || (cc32.empty? ? qbe_target : "i386")
direct_obj = emitter == "ssa" && !LTO[:parted] && !il_only && asm_on == 0 &&
             csky == 0 && mingw == 0 &&
             ENV["NFCXX_GCC"].to_s.empty? &&
             ENV["NFCXX_QBE"].to_s.empty? &&
             ["", "qbe-as"].include?(ENV["NFCXX_PATHB_AS"].to_s) &&
             (!rv32 || ENV["NFCXX_PATHB_AS"].to_s == "qbe-as") &&   # (GNU as also marks calls for the linker to shorten)
             %w[amd64_sysv i386 arm64 rv64 rv32 rv32i rv32f rv32d].include?(direct_obj_target) &&
             asopt.empty? && keep.empty? && ir_count.nil? &&
             safe_on == 0 && nofp == 0 && fsections == 0 && debug_on == 0 &&
             (ENV["NFCXX_SSA_CHUNK_MB"].to_s.empty? || ENV["NFCXX_SSA_CHUNK_MB"].to_f <= 0)
direct_obj_done = false
if emitter == "ssa" && !LTO[:parted]
  run_ssa = lambda do
    if direct_obj
      obj_args = ["--obj", "-o", out, *i386opt, *pic, *nopie, *ldopt, *safe, *asan, *prof, *prof_cxx, *debug, ir]
      r = ssa_build_status(ssa_timeout, obj_args, emit_err, File.size(ir))
      if r == 0
        direct_obj_done = true
        next 0
      elsif r == 3 && first_line(emit_err).start_with?("pathb-ssa-build: --obj:")
        next ssa_build_status(ssa_timeout, ssa_args, emit_err, File.size(ir))
      end
      r
    else
      ssa_build_status(ssa_timeout, ssa_args, emit_err, File.size(ir))
    end
  end
  rc = run_ssa.call
  if rc != 0 && rc != 124 && rc != 5 && rc != 98 && raw == 1   # the optimized IR is refused: emit the unoptimized one
    warn("pathb-cc: #{src}: the optimized IR is refused (#{first_line(emit_err)}), using the unoptimized IR")
    FileUtils.cp("#{ir}.raw", ir)
    rc = run_ssa.call
  end
  if rc != 0
    # a function outside the SSA route's subset refuses the unit (no fallback to the mruby emitter)
    if rc == 124
      warn("pathb-cc: #{src}: SSA route: ran over #{ssa_timeout} s (--timeout) and was stopped")
    else
      warn("pathb-cc: #{src}: SSA route: #{first_line(emit_err)}")
    end
    unless keep.empty?
      FileUtils.mkdir_p(keep)
      FileUtils.cp(ir, keep)
    end
    exit rc
  end
  # the vectorizer's report (--vec-report): tools/pathb-cg's lines, with the unit's name
  if vec_report
    File.read(emit_err).each_line { |l| warn("#{src}: #{l.chomp.delete_prefix("pathb-cg: ")}") if l.start_with?("pathb-cg: ") && l.include?(": loop ") }
  end
  if il_only
    File.open(out, "a") { |f| f.write("# pathb-object #{[File.binread(vec_obj)].pack("m0")}\n") } if vec_obj
    unless keep.empty?
      FileUtils.mkdir_p(keep)
      FileUtils.cp(ir, keep)
    end
    exit 0
  end
end

if emitter == "mruby"
  ssa = File.join(tmp, "#{n}.ssa")
  rc = qbe_emit_status(*ldopt, *emitopt, *safe, ir, out: ssa, err: emit_err)
  if rc != 0
    warn("pathb-cc: #{src}: #{first_line(emit_err)}")
    unless keep.empty?
      FileUtils.mkdir_p(keep)
      FileUtils.cp(ir, keep)
    end
    exit rc
  end
  rc = status_of(File.join(ROOT, "build", "pathb-cg", "pathb-cg"), "-t", qbe_target, ssa, out: s_path)
  exit(rc == 1 ? 98 : rc) if rc != 0
  # QBE has no weak linkage: .weak for the IR's (weak) definitions
  aw_err = File.join(tmp, "#{n}.aw")
  rc = qbe_emit_status("--append-weak", ssa, s_path, qbe_target, err: aw_err)
  if rc != 0
    warn("pathb-cc: #{src}: #{first_line(aw_err)}")
    unless keep.empty?
      FileUtils.mkdir_p(keep)
      FileUtils.cp(ir, keep)
    end
    exit rc
  end
end

if ir_count
  counted = File.join(tmp, "#{n}.ir.s")
  # tls: local-exec, which only an executable can use; position-independent code for a shared object counts in globals
  ir_storage ||= pic.empty? ? "tls" : "global"
  die("pathb-cc: --profile-ir: tls counters are not position-independent (use global or atomic with --pic)") if ir_storage == "tls" && !pic.empty?
  run!(File.join(ROOT, "scripts", "pathb-ircount.rb"), "--mode=#{ir_count}", "--storage=#{ir_storage}", s_path, counted)
  FileUtils.mv(counted, s_path)
end

unless keep.empty?
  FileUtils.mkdir_p(keep)
  FileUtils.cp(ir, keep)
  FileUtils.cp(s_path, keep)
  ssa = File.join(tmp, "#{n}.ssa")
  FileUtils.cp(ssa, keep) if File.file?(ssa)
end

# macOS: the IR (--lto) goes into the object with the assembly, or with the link that joins the vector helpers (lto_sections). And an internal
# name that crosses a cut of a link's module (FILE.hidden, scripts/pathb-lto.rb own_names) is a hidden symbol where it is defined.
lto_stored = false
lto_sections = []
if lto_macho && LTO[:on] && !LTO[:ir] && !LTO[:off] && ENV["PATHB_IR"].to_s.empty?
  payload = lto_payload(raw == 1 ? "#{ir}.raw" : ir, tmp, lto_extra(safe_on, asan_on, prof_on, src, ld_trap), "1")
  if payload
    if vec_obj then lto_sections = ["-sectcreate", "__LLVM", "__nfcxx_lto", payload, "-sectcreate", "__LLVM", "__nfcxx_lto_vh", vec_obj]
    else File.open(s_path, "a") { |f| f.write(lto_macho_sections(payload)) }
    end
    lto_stored = true
  end
elsif lto_macho && LTO[:ir] && File.size?("#{LTO[:ir]}.hidden")
  labels = {}
  File.read(s_path).split("\n").each { |l| labels[l.delete_prefix("\"").chomp(":").chomp("\"")] = true if l.end_with?(":") }
  names = File.read("#{LTO[:ir]}.hidden").split("\n").map { |s| "_#{s}" }.select { |s| labels[s] }
  File.open(s_path, "a") { |f| f.write(names.map { |s| "\t.globl #{s}\n\t.private_extern #{s}\n" }.join) }
end

if asm_on == 1
  FileUtils.mv(s_path, out)   # -S: the assembly is the output (no assembler, no vector-helper join)
  exit 0
elsif LTO[:parted] || direct_obj_done
  nil   # the object is written already
elsif csky == 1
  # NFCXX_CSKY_MERGER: scripts/csky-outline.py, which shares repeated instruction runs (exceptions unwind as before)
  merger = ENV["NFCXX_CSKY_MERGER"].to_s
  unless merger.empty?
    merged = File.join(tmp, "#{n}.merged.s")
    run!("python3", "-I", merger, "--as", "#{csky_prefix}as -mcpu=#{csky_cpu}", s_path, merged)
    s_path = merged
  end
  run!(csky_assembler(csky_prefix), "-mcpu=#{csky_cpu}", *asopt, "-o", out, s_path)
elsif rv32
  unless ENV["NFCXX_PATHB_AS"].to_s == "qbe-as" && own_assembler?(rv32, ["-mabi=#{PathbRv32.abi(rv32)}", *asopt], s_path, out, File.join(tmp, "#{n}.as"))
    run!("#{PathbRv32.prefix}as", "-march=#{PathbRv32.march(rv32)}_zicsr_zifencei", "-mabi=#{PathbRv32.abi(rv32)}", *asopt, "-o", out, s_path)
  end
elsif mingw == 1
  # NFCXX_MINGW_AS: another assembler with GNU as's command line
  other = ENV["NFCXX_MINGW_AS"].to_s
  unless other.empty? && own_assembler?("amd64_win", asopt, s_path, out, File.join(tmp, "#{n}.as"))
    run!(other.empty? ? "x86_64-w64-mingw32-as" : other, *asopt, "-o", out, s_path)
  end
elsif !ENV["NFCXX_GCC"].to_s.empty?
  # cosmocc does not take assembly input; the QBE output is x86_64 ELF, as gcc-cc does (--cosmo)
  run!("as", *asopt, "-o", out, s_path)
elsif own_assembler?(cc32.empty? ? qbe_target : "i386", asopt, s_path, out, File.join(tmp, "#{n}.as"))
  # done
else
  asw = asopt.map { |x| "-Wa,#{x}" } + ENV["NFCXX_PREFIX_MAP"].to_s.split("\n").grep(/\A-f(?:file|debug)-/)
  arch = { "amd64_apple" => %w[-arch x86_64], "arm64_apple" => %w[-arch arm64] }[qbe_target] || []   # (the other Mac's code too)
  run!("cc", *cc32, *arch, "-c", *asw, "-o", out, s_path)
end

# the vector helpers join the object (a relocatable link)
if vec_obj
  joined = File.join(tmp, "#{n}.joined.o")
  # (the helpers carry no DSP attribute, which ld refuses to mix: see scripts/nfcxx-csky.rb)
  mix = csky == 1 && csky_cpu.end_with?("803e", "803ef") ? ["--no-warn-mismatch"] : []
  run!(csky == 1 ? "#{csky_prefix}ld" : mingw == 1 ? "x86_64-w64-mingw32-ld" : "ld", *mix, "-r", *lto_sections, "-o", joined, out, vec_obj)
  FileUtils.mv(joined, out)
  [vec_list, File.join(tmp, "vh.cc")].each { |f| FileUtils.cp(f, keep) } unless keep.empty?
end

# --lto: the IR as the front end wrote it (before the passes) joins the object, with the unit's GNU vector helpers when it has any
if LTO[:on] && !LTO[:ir] && !lto_stored
  why = LTO[:off] ? "not with #{LTO[:off]}" : nil
  # (ELF: x86-64, arm64, and the 32-bit x86 target's objects, which objcopy and the link step read as well; COFF: Windows x64)
  why ||= "gzip failed" if lto_macho && ENV["PATHB_IR"].to_s.empty?
  why ||= "x86 and arm64 Linux, arm64 macOS, Windows x64, C-SKY and RV32 only" unless lto_macho || lto_elf || rv32 || (uname_s == "Linux" && (mingw == 1 || csky == 1))
  why ||= "the IR was given (PATHB_IR)" unless ENV["PATHB_IR"].to_s.empty?
  if why.nil?
    why = lto_embed(raw == 1 ? "#{ir}.raw" : ir, out, tmp, lto_extra(safe_on, asan_on, prof_on, src, ld_trap), vec_obj)
  end
  # (said only when asked: -flto in a build's flags is not a mistake on a target that has no section for the IR)
  warn("pathb-cc: #{src}: -flto: the IR is not stored (#{why}); the object links as without -flto") if why && ENV["NFCXX_LTO_VERBOSE"] == "1"
end
