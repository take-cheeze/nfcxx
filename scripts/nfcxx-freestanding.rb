#!/usr/bin/env ruby
# nfcxx's --freestanding, --emit-c, --emit-hip and -E paths and the Path B compile and link of a freestanding program,
# ported from the bash in nfcxx: the argument checks that come before the back end is chosen, the --target checks, the
# include and GNU-version setup of the front end, the EDG front end run that prints the generated C (cpfe with
# --gen_c_file_name), the rewriter exec of --emit-hip, the preprocessor exec of -E, and the Path B compile (pathb-cc per
# source, -c or the link's objects) and link (cc with EDG's runtime and libc), the C inputs (pathb-cc or gcc per file, then
# cc or gcc to link them or to copy their objects), and the hosted Path B compile (-c).
#
#   ruby scripts/nfcxx-freestanding.rb --facts=FILE -- ARG...      the facts of a file (the tests)
#   ruby scripts/nfcxx-freestanding.rb --tabs --live=ROOT -- ARG...  the facts of this machine; the plan is one command per
#                          line, its fields separated by tabs (the form scripts/nfcxx-run.rb reads), and no STATUS line
#
# prints the commands the bash runs for ARG..., one per line, then "STATUS n" (the exit status the bash ends with):
#   ENV NAME=VALUE         a variable the bash exports for the programs that follow (EDG_CPFE_DEFAULT_OPTIONS): printed
#                          before each RUN line it applies to, as the stub logs it
#   RUN PROGRAM ARG...     a program the driver runs (ROOT/build/edg/bin/cpfe, ROOT/scripts/pathb-cc.rb, cc); its output is
#                          not part of the plan
#   CAT FILE               the bash's cat of a file to standard output (the generated C of --emit-c)
#   EXEC PROGRAM ARG...    the program replaces nfcxx (--emit-hip: ROOT/build/cuda-rewrite; -E: g++). No STATUS line: the
#                          exit status is the program's.
# ROOT stands for the repository, WORK for the working directory, TMP for a temporary directory (mktemp -d). The live
# facts (--live) give WORK as the working directory's real path, as the bash's abs_path does. The live plan covers the
# --emit-c and --emit-hip lists only (the Path B compile of freestanding programs is planned from the facts file).
# A refusal in the tabs form prints nothing (the bash makes it, and nfcxx.rb runs the bash).
#
# A refusal the bash makes before it runs anything (status 2: no input files, a bad --dialect, --target without
# --freestanding or --emit-c, an unknown --target, --emit-hip without one .cu, C sources with --emit-c, a module
# with --emit-c, a source on stdin without -E, -x with a language other than C++, Path B on a host it does not
# compile freestanding programs on, an unknown --backend) prints only "STATUS 2". Any argument list
# outside the paths above, or one whose bash run would go on into a path not ported (the gcc backend for C++ sources,
# a hosted link (C++ or C with no -c), hosted Path B on macOS or Linux aarch64, modules, a cu input, -fsanitize, objects
# and libraries on the link line), exits 3 with
# "unported: ..." on stderr and prints nothing on stdout.
#
# FILE holds the facts the bash reads from the machine (tests/nfcxx-freestanding/run.sh writes it):
#   uname NAME              uname -s (Linux, Darwin)
#   machine NAME            uname -m
#   cxx-clang 0|1           the host C++ compiler (g++) is clang
#   gnu-dump VERSION        g++ -dumpfullversion (empty or absent: none)
#   host-sys DIR            a directory of the host C++ library, in host_sys_includes' order
#   target-table NAME       EDG's lib_NAME table exists (--target=NAME)
#   eh-tls 1                ${EDG}/../eh-tls exists
#   module PATH             PATH declares or imports a C++ module
#   exists PATH             PATH (relative to WORK) is an existing directory (abs_path of an -I with a slash)
#   pathb-ldrt PATH         what scripts/pathb-ldrt.rb prints, relative to ROOT (libnfcxxld.a, the long double helpers)
#   sycl-header DIR         DIR (a -I value) holds sycl/detail/kernel_desc.hpp (the SYCL two-pass check of -c); none here
#   work-parent NAME        the directory above WORK, as the bash's abs_path prints it (".." in an -I value); run.sh
#                           writes the placeholder PARENT and maps the sandbox's parent to it in the bash's output
#
# Assumed, not read: the environment (NFCXX_* variables are not set, as the harness runs the bash with none), the
# built repository tools (ensure_tool finds build/cuda-rewrite and build/edg/bin/eccp fresh), the EDG base directory,
# which the front end runs in, and the link's libC.a (ROOT/build/edg/lib/libC.a, passed by path whether it exists or not).
# Path B's -I/-D/-U/-include/-std options come from the command line; -isystem and -m reach no Path B command line
# (the bash passes -isystem to eccp and the gcc -dM probe feeds eccp's -D options only), so the port does not model them
# for Path B.

require "open3"
require_relative "host-sys"

class Unported < StandardError
end

# the bash ends with this status (after a refusal it makes before it runs anything)
class Ends < StandardError
  attr_reader :status

  def initialize(status)
    super("status #{status}")
    @status = status
  end
end

ROOT = "ROOT".freeze
WORK = "WORK".freeze
TMP = "TMP".freeze
EDG_BIN = "ROOT/build/edg/bin".freeze
EDG_BASE = "ROOT/build/edg-base".freeze
# the targets for which the driver passes --unsigned_chars (plain char is unsigned on their ABIs)
EDG_LIBC = "ROOT/build/edg/lib/libC.a".freeze
UNSIGNED_CHAR_TARGETS = %w[linux_aarch64 linux_armv7 linux_riscv32 linux_riscv64].freeze
# the machines Path B compiles freestanding programs on, per host (pb_fs_host in nfcxx)
PATHB_FS_MACHINES = { "Linux" => %w[x86_64 aarch64 arm64], "Darwin" => %w[arm64] }.freeze

class Facts
  def initialize(path = nil)
    @single = {}
    @lists = Hash.new { |h, k| h[k] = [] }
    return if path.nil?

    File.foreach(path) do |line|
      line = line.chomp
      next if line.empty? || line.start_with?("#")
      key, value = line.split(" ", 2)
      value ||= ""
      @single[key] ||= value
      @lists[key] << value
    end
  end

  def value(key)
    @single[key]
  end

  def list(key)
    @lists[key]
  end

  def flag?(key)
    @single[key] == "1"
  end

  def exists?(path)
    list("exists").include?(path)
  end

  def module?(path)
    list("module").include?(path)
  end

  def target?(name)
    list("target-table").include?(name)
  end

  def sycl_header?(dir)
    list("sycl-header").include?(dir)
  end

  # the working directory (WORK) and the absolute path of a name in it, as the bash's abs_path makes it
  def work
    "WORK"
  end

  def abs_path(name)
    "#{work}/#{name}"
  end

  def live?
    false
  end
end

# The facts of this machine (--live=ROOT): each fact is probed when the port asks for it, with the commands the bash runs.
# The bash's own probes (scripts/host-sys.rb) are used for the host compiler. The port refuses (unported) what it cannot
# read: the NFCXX_* and EDG_* variables the bash reads, a missing front end, a rewriter the bash would build first (it is
# stale or missing: ensure_tool runs for every argument list), and a Path B fact (pathb-ldrt) that only the link path uses.
class LiveFacts < Facts
  def initialize(root, cwd)
    super()
    @root = root
    @cwd = cwd
    @probes = {}
    @host_sys = nil
    # CUDA_HOME is read by the --emit-hip plan only (the bash exports NFCXX_SYSTEM_PATHS from it: plan() gives that line),
    # so it is a fact here and the other emit plans refuse it
    @cuda_home = ENV["CUDA_HOME"].to_s.empty? ? nil : ENV["CUDA_HOME"]
    ENV.each_key do |name|
      next unless (name.start_with?("NFCXX_") && name != "NFCXX_DRIVER_TRACE") ||
                  %w[EDG_BASE EDG_BUILD EDG_CPFE_DEFAULT_OPTIONS EDG_OBJ_TO_EXEC_DEFAULT_OPTIONS].include?(name)

      raise Unported, "environment #{name} (the live facts do not read it)"
    end
    edg_bin = File.join(root, "build/edg/bin/cpfe")
    raise Unported, "the EDG front end is not built (build/edg/bin/cpfe)" unless File.executable?(edg_bin)
    raise Unported, "build/cuda-rewrite is not fresh (the bash builds it first)" unless fresh_tool?(File.join(root, "tools/cuda-rewrite"), File.join(root, "build/cuda-rewrite"))
  end

  def live?
    true
  end

  # CUDA_HOME when it is set (the bash's CUDA_HOME test is non-empty), else nil
  attr_reader :cuda_home

  def work
    @cwd
  end

  def abs_path(name)
    HostSys.abs_path(File.join(@cwd, name))
  end

  def exists?(path)
    File.directory?(File.join(@cwd, path))
  end

  # a source that may declare or import a module: refused as one (the bash's module check is not read here)
  def module?(path)
    f = File.join(@cwd, path)
    # a missing source: the bash's module check (grep) fails with a message the port does not reproduce
    raise Unported, "#{path} is not a file (the bash's module check reports it)" unless File.file?(f)

    File.foreach(f, mode: "rb").any? { |l| l.match?(/\A[[:space:]]*(export[[:space:]]+)?(module|import)\b/n) }
  end

  def target?(name)
    File.directory?(File.join(@root, "build/edg-base/lib_#{name}"))
  end

  def sycl_header?(dir)
    File.file?(File.join(@cwd, dir, "sycl/detail/kernel_desc.hpp"))
  end

  def list(key)
    return @host_sys ||= HostSys.sys_includes("c++") if key == "host-sys"

    super
  end

  def value(key)
    @probes.fetch(key) { @probes[key] = probe(key) }
  end

  def flag?(key)
    value(key) == "1"
  end

  private

  def probe(key)
    case key
    # (from /proc where HostSys.uname would read it there: no process for either)
    when "uname" then HostSys.uname_proc("-s") || Open3.capture2("uname", "-s", err: File::NULL).first.chomp
    when "machine" then HostSys.uname_proc("-m") || Open3.capture2("uname", "-m", err: File::NULL).first.chomp
    when "cxx-clang" then HostSys.dialect == "clang" ? "1" : "0"
    when "clang-version" then HostSys.clang_version
    when "gnu-dump"
      out, status = Open3.capture2(HostSys.cxx, "-dumpfullversion", err: File::NULL)
      status.success? ? out.chomp : nil
    when "work-parent" then File.dirname(@cwd)
    when "eh-tls" then File.file?(File.join(@root, "build/edg/eh-tls")) ? "1" : nil
    else raise Unported, "#{key} is not in the live facts"
    end
  rescue SystemCallError
    raise Unported, "#{key} cannot be probed"
  end

  # ensure_tool's freshness test: the binary is executable and no source in DIR (a .c, .cpp, .h, .hpp, .inc or .rb file)
  # is newer than it
  def fresh_tool?(dir, out)
    return false unless File.file?(out) && File.executable?(out)

    newer = Dir.children(dir).select { |n| n.match?(/\.(c|cpp|h|hpp|inc|rb)\z/) }.map { |n| File.join(dir, n) }
    newer.none? { |f| File.file?(f) && File.mtime(f) > File.mtime(out) }
  rescue SystemCallError
    false
  end
end

# host_gnu_version: major*10000 + minor*100 + patch from g++ -dumpfullversion; 150000 for a clang host without it
def host_gnu_version(facts)
  ver = facts.value("gnu-dump").to_s
  if ver.empty?
    return facts.flag?("cxx-clang") ? "150000" : nil
  end
  maj, min, pat = ver.split(".")
  (maj.to_i * 10000 + min.to_i * 100 + pat.to_i).to_s
end

# host_clang_version: the --clang_version value of the host clang (clang 21 is capped at 200000), or nil; the live facts
# read the version (host-sys.rb's host_clang_version), and a clang without one has none
def host_clang_version(facts)
  return nil unless facts.flag?("cxx-clang")

  facts.value("clang-version") || (facts.live? ? nil : "200000")
end

# the host is macOS: the uname fact when the facts have it, else the Ruby host (the driver's facts may have no uname)
def darwin_host?(facts)
  uname = facts.value("uname")
  uname.nil? ? RbConfig::CONFIG["host_os"].include?("darwin") : uname == "Darwin"
end

# pb_fs_host: Path B compiles freestanding programs on this host (x86-64 and aarch64 Linux, arm64 macOS)
def pb_fs_host?(facts)
  (PATHB_FS_MACHINES[facts.value("uname")] || []).include?(facts.value("machine"))
end

# abs_path of an -I value as the bash makes it (scripts/host-sys.sh): the directory of the value is entered and printed
# physically, the basename is joined to it. The directory is resolved from WORK: a name must be a directory the facts
# list, and ".." goes back up (a ".." from WORK is the directory above it, the fact work-parent). A directory that does
# not exist is not modelled (abs_path then prints the value as given). Used by the EDG front end's command line (--emit-c).
def abs_include(value, facts)
  raise Unported, "-I#{value}: an absolute path" if value.start_with?("/")
  raise Unported, "-I#{value}: a trailing slash" if value.end_with?("/")
  dir = resolve_dir(File.dirname(value), value, facts)
  facts.live? ? facts.abs_path(value) : "#{dir}/#{File.basename(value)}"
end

def resolve_dir(dir, value, facts)
  parts = []
  above = false
  dir.split("/").each do |c|
    next if c.empty? || c == "."
    if c == ".."
      if !parts.empty?
        parts.pop
      elsif above
        raise Unported, "-I#{value}: two directories above the work directory"
      else
        above = true
      end
    else
      raise Unported, "-I#{value}: a name in the directory above WORK" if above
      parts << c
      raise Unported, "-I#{value}: its directory is not a fact" unless facts.exists?(parts.join("/"))
    end
  end
  base = facts.work
  if above
    base = facts.value("work-parent")
    raise Unported, "-I#{value}: the directory above WORK is not a fact" if base.nil?
  end
  File.join(base, *parts)
end

# the argument loop of nfcxx for the options in this port; anything else is unported
def parse(argv)
  o = { emit_c: false, emit_hip: false, fs: false, target: nil, gnu: nil, dialect: nil, backend: nil, std: "--c++23",
        cflags: [], user_inc: [], srcs: [], cu: [], cfiles: [], diag: [], compile_only: false, preprocess: false,
        ppflags: [], xlang: "", stdin: false, out: "a.out", outset: false, sysdirs: [], preinc: [], isa: [], optlvl: "-O2" }
  i = 0
  while i < argv.size
    a = argv[i]
    case a
    when "--emit-c" then o[:emit_c] = true
    when "--emit-hip" then o[:emit_hip] = true
    when "--freestanding" then o[:fs] = true
    when /\A--target=(.*)\z/m then o[:target] = Regexp.last_match(1)
    when /\A--gnu-version=(.*)\z/m then o[:gnu] = Regexp.last_match(1)
    when /\A--dialect=(.*)\z/m then o[:dialect] = Regexp.last_match(1)
    when /\A--backend=(.*)\z/m
      o[:backend] = Regexp.last_match(1)
      raise Unported, "--backend= with an empty value" if o[:backend].empty?
    when /\A-std=c\+\+(.*)\z/m then o[:std] = "--c++#{Regexp.last_match(1)}"
    when /\A-std=gnu\+\+(.*)\z/m then o[:std] = "--c++#{Regexp.last_match(1)}"
    when "-o"
      raise Unported, "-o without a value" if i + 1 >= argv.size
      o[:out] = argv[i + 1]
      o[:outset] = true
      i += 1
    when "-c" then o[:compile_only] = true
    when "-E" then o[:preprocess] = true
    when "-P" then o[:ppflags] << "-P"
    when "-" then o[:stdin] = true
    when "-x"
      raise Unported, "-x without a value" if i + 1 >= argv.size
      o[:xlang] = argv[i + 1]
      i += 1
    when "-include"
      raise Unported, "-include without a value" if i + 1 >= argv.size
      o[:preinc] << argv[i + 1]
      i += 1
    when "-isystem"
      raise Unported, "-isystem without a value" if i + 1 >= argv.size
      o[:sysdirs] << argv[i + 1]
      i += 1
    when /\A-isystem./ then o[:sysdirs] << a.delete_prefix("-isystem")
    when /\A-m/ then o[:isa] << a
    when "-I", "-D", "-U"
      raise Ends, 2 if i + 1 >= argv.size
      o[:cflags] << "#{a}#{argv[i + 1]}"
      o[:user_inc] << argv[i + 1] if a == "-I"
      i += 1
    when /\A-I./
      o[:cflags] << a
      o[:user_inc] << a[2..]
    when /\A-[DU]./ then o[:cflags] << a
    when "-Wno-narrowing" then o[:diag] << "--diag_warning=narrowing_conversion"
    when "-O", "-O0", "-O1", "-O2", "-O3", "-O4", "-Os", "-Og", "-Oz" then o[:optlvl] = a == "-O" ? "-O1" : a # last wins
    when /\A-O/ then raise Unported, "option #{a}: only -O, -O0, -O1, -O2, -O3, -O4, -Os, -Og, -Oz"
    when "-fexceptions", "-fwrapv", "-fno-strict-aliasing", "-pipe", "-w", "-fvisibility-inlines-hidden" then nil
    when /\A-W/, /\A-fvisibility=/ then nil
    when /\A-/ then raise Unported, "option #{a}"
    when /\.cu\z/ then o[:cu] << a
    when /\.c\z/ then o[:cfiles] << a
    when /\.cpp2\z/, /\.o\z/, /\.a\z/, /\.so(?:\.[0-9]+)*\z/ then raise Unported, "input #{a}"
    else
      raise Unported, "input #{a} in a directory" if a.include?("/")
      o[:srcs] << a
    end
    i += 1
  end
  o
end

# A plan row is [KIND, FIELD...]: the words of a command line (the tabs form joins them with tabs, the test form with spaces).
# The EDG front end's line (cpfe runs in the EDG base directory; its defaults come from EDG_CPFE_DEFAULT_OPTIONS)
def run_lines(env, prog, args)
  out = []
  out << ["ENV", env] if env
  out << ["RUN", prog, *args]
  out
end

# -E: the host C++ compiler preprocesses (exec), with the options the bash gives it, before anything else is checked
def preprocess_plan(o)
  args = ["-E", "-std=#{o[:std].delete_prefix('--')}"]
  args += ["-x", o[:xlang]] unless o[:xlang].empty?
  args += o[:ppflags]
  args += o[:cflags]
  args += o[:sysdirs].map { |d| "-isystem#{d}" }
  o[:preinc].each { |f| args += ["-include", f] }
  args += o[:srcs]
  args << "-" if o[:stdin]
  args += ["-o", o[:out]] if o[:outset]
  [["EXEC", "g++", *args]]
end

# --emit-c: the EDG front end alone, its generated C on stdout (hosted or freestanding): the front end writes the C to a
# temporary file, and the bash prints it
def emit_plan(o, facts, dialect, sys_inc, env, source)
  raise Unported, "-isystem in a hosted --emit-c (the host's include lists are not ported)" unless o[:sysdirs].empty? || o[:fs]
  raise Unported, "host #{facts.value('uname')}" unless facts.value("uname") == "Linux"
  inc = o[:fs] ? ["-I#{ROOT}/lib"] : sys_inc + ["--sys_include=#{EDG_BASE}/include"]
  # each -I goes in front of the ones before it, as the bash prepends them in order
  o[:user_inc].each { |v| inc = ["-I#{abs_include(v, facts)}"] + inc }
  eh_tls = facts.flag?("eh-tls") ? ["--nfcxx_eh_thread_local"] : []
  args = ["-D_POSIX_SOURCE", "-D__CHAR_BIT__=8", o[:std], "--#{dialect}"] + eh_tls +
         env[:gnu_opts] + o[:diag] + inc + ["--gen_c_file_name=#{TMP}/out.c", facts.abs_path(source)]
  run_lines(env[:line], "#{EDG_BIN}/cpfe", args) + [["CAT", "#{TMP}/out.c"], ["STATUS", "0"]]
end

def host_dialect(facts)
  facts.flag?("cxx-clang") ? "clang" : "g++"
end

# the options of every Path B compile (pb_flags in nfcxx, in its order): the diagnostics, --dialect=clang when asked for,
# then the freestanding front end's (--freestanding --eh-runtime --gnu-version, -I lib), or the hosted --gnu-version
def pb_flags(o, dialect, gnu)
  pb = o[:diag].dup
  pb << o[:optlvl] unless o[:optlvl] == "-O2" # pathb-cc.rb's -O level; only when not the default
  pb << "--dialect=clang" if dialect == "clang" && !o[:dialect].nil?
  if o[:fs]
    pb += ["--freestanding", "--eh-runtime", "--gnu-version=#{gnu}", "-I#{ROOT}/lib"]
  elsif !o[:gnu].nil? && !o[:gnu].empty?
    pb << "--gnu-version=#{o[:gnu]}"
  end
  pb
end

# the compile and link of the sources, in the bash's order. The C inputs come first: one run each (pathb-cc -std=c11
# under Path B, gcc -c -O2 -fwrapv -fno-strict-aliasing under the gcc backend), the object TMP/N.o. Then, with C inputs
# only: -c copies each object to its name (or -o names the one object: more than one is status 2, after the compiles);
# otherwise cc (Path B: EDG's runtime, the long double helpers, the C++ libraries of the host) or gcc links them.
# With C++ sources (Path B only): -c compiles each one (pathb-cc, -o names it); otherwise each source's object
# (TMP/pN.o) and the link cc -o OUT C-objects P-objects ldrt libC.a -lpthread -lm (freestanding only). The C objects of a
# -c compile with C++ sources are compiled and not kept, as the bash does.
def build_plan(o, facts, env, dialect, gnu, backend)
  pb = pb_flags(o, dialect, gnu)
  lines = []
  cobjs = []
  o[:cfiles].each_with_index do |f, n|
    obj = "#{TMP}/#{n}.o"
    if backend == "pathb"
      lines += run_lines(env, "#{ROOT}/scripts/pathb-cc.rb", pb + ["-std=c11"] + o[:cflags] + [f, "-o", obj])
    else
      lines += run_lines(env, "gcc", ["-c", o[:optlvl], "-fwrapv", "-fno-strict-aliasing"] + o[:cflags] + [f, "-o", obj])
    end
    cobjs << obj
  end
  darwin = facts.value("uname") == "Darwin"
  unless o[:cfiles].empty?
    if o[:srcs].empty? && o[:compile_only]
      return lines + [["STATUS", "2"]] if o[:outset] && cobjs.size != 1
      o[:cfiles].each_with_index do |f, i|
        dst = o[:outset] ? o[:out] : File.basename(f, ".c") + ".o"
        lines << ["CP", cobjs[i], dst]
      end
      return lines + [["STATUS", "0"]]
    end
    if o[:srcs].empty?
      if backend == "pathb"
        ldrt = facts.value("pathb-ldrt")
        raise Unported, "the output of scripts/pathb-ldrt is not a fact" if ldrt.nil?
        libs = darwin ? ["-lc++", "-lm"] : ["-lstdc++", "-lm", "-latomic"]
        lines += run_lines(env, "cc", cobjs + o[:cflags] + ["-o", o[:out], "#{ROOT}/#{ldrt}", EDG_LIBC] + libs)
      else
        lines += run_lines(env, "gcc", cobjs + o[:cflags] + ["-o", o[:out]])
      end
      return lines + [["STATUS", "0"]]
    end
  end
  cxx_std = "-std=c++#{o[:std].delete_prefix('--c++')}"
  pre = o[:preinc].flat_map { |f| ["-include", f] }
  common = pb + [cxx_std] + o[:cflags] + pre
  if o[:compile_only]
    o[:srcs].each do |f|
      dst = o[:outset] ? o[:out] : File.basename(f).sub(/\.[^.]*\z/, "") + ".o"
      lines += run_lines(env, "#{ROOT}/scripts/pathb-cc.rb", common + [f, "-o", dst])
    end
  else
    ldrt = facts.value("pathb-ldrt")
    raise Unported, "the output of scripts/pathb-ldrt.rb is not a fact" if ldrt.nil?
    pobjs = []
    o[:srcs].each_with_index do |f, n|
      obj = "#{TMP}/p#{n}.o"
      lines += run_lines(env, "#{ROOT}/scripts/pathb-cc.rb", common + [f, "-o", obj])
      pobjs << obj
    end
    # on macOS the tables' personality (__gxx_personality_v0, libc++abi's) is a dylib symbol: the Linux link gets it from
    # the libstdc++ that pathb-ldrt.rb's INPUT script names, which ld64 cannot read, so the library is named here
    cxx = darwin_host?(facts) ? ["-lc++"] : []
    link = ["-o", o[:out]] + cobjs + pobjs + ["#{ROOT}/#{ldrt}"] + cxx + [EDG_LIBC, "-lpthread", "-lm"]
    lines += run_lines(env, "cc", link)
  end
  lines + [["STATUS", "0"]]
end

def plan(argv, facts)
  o = parse(argv)
  # the live plan covers the emit modes (the Path B compile and link are checked against the facts file only)
  raise Unported, "the live plan covers --emit-c and --emit-hip only" if facts.live? && !(o[:emit_c] || o[:emit_hip])
  raise Unported, "environment CUDA_HOME (the --emit-c plan does not read it)" if facts.live? && facts.cuda_home && !o[:emit_hip]
  # the sources the bash counts: the .cu and .cpp inputs (ncpp), then the .c files apart
  sources = o[:cu] + o[:srcs]
  raise Ends, 2 if sources.empty? && o[:cfiles].empty? && !o[:stdin]

  if o[:emit_hip]
    raise Ends, 2 unless o[:cu].size == 1
    # the bash exports NFCXX_SYSTEM_PATHS (CUDA_HOME first) before its arguments are read: the rewriter reads it
    exports = facts.live? && facts.cuda_home ? [["ENV", "NFCXX_SYSTEM_PATHS=#{facts.cuda_home}"]] : []
    return exports + [["EXEC", "#{ROOT}/build/cuda-rewrite", "--hip", *o[:cflags], o[:cu][0]]]
  end

  raise Unported, "cu inputs (the rewriter runs before the rest)" unless o[:cu].empty?
  # the SYCL two-pass build of a -c compile whose -I directory holds the oneAPI kernel header (not a fact here)
  if o[:compile_only] && sources.size == 1 && o[:cfiles].empty? && !o[:preprocess] && !o[:emit_c] &&
     o[:user_inc].any? { |d| facts.sycl_header?(d) }
    raise Unported, "the SYCL two-pass build (-I directory with sycl/detail/kernel_desc.hpp)"
  end
  return preprocess_plan(o) if o[:preprocess]

  raise Ends, 2 if o[:stdin]
  raise Ends, 2 unless ["", "c++", "none"].include?(o[:xlang])
  dialect = o[:dialect] || host_dialect(facts)
  raise Ends, 2 unless %w[g++ clang].include?(dialect)

  if sources.any? { |s| facts.module?(s) }
    raise Ends, 2 if o[:emit_c]
    raise Ends, 2 unless o[:cfiles].empty?
    raise Unported, "C++ modules (docs/notes/modules.md)"
  end

  # the front-end include and GNU-version setup
  if o[:fs]
    gnu = o[:gnu].nil? || o[:gnu].empty? ? "130000" : o[:gnu]
    sys_inc = []
  else
    sys_inc = facts.list("host-sys").map { |d| "--sys_include=#{d}" }
    gnu = o[:gnu].nil? || o[:gnu].empty? ? host_gnu_version(facts) : o[:gnu]
  end

  gnu_opts = []
  if dialect == "clang"
    cv = host_clang_version(facts)
    gnu_opts = ["--clang_version=#{cv}"] if cv
  elsif gnu && !gnu.empty?
    gnu_opts = ["--gnu_version=#{gnu}"]
  end

  target = o[:target]
  if target && !target.empty?
    raise Unported, "--target=linux_k1om" if target == "linux_k1om"
    raise Ends, 2 unless o[:fs]
    raise Ends, 2 unless o[:emit_c]
    raise Ends, 2 unless facts.target?(target)
    gnu_opts += ["--target", target]
    gnu_opts << "--unsigned_chars" if UNSIGNED_CHAR_TARGETS.include?(target)
  end

  # EDG_CPFE_DEFAULT_OPTIONS is exported for every program that runs after this point (the value keeps a trailing space,
  # as the bash's "${gnu_opts[*]} ${EDG_CPFE_DEFAULT_OPTIONS:-}" leaves it)
  env = { gnu_opts: gnu_opts, line: gnu_opts.empty? ? nil : "EDG_CPFE_DEFAULT_OPTIONS=#{gnu_opts.join(' ')} " }

  raise Ends, 2 if o[:emit_c] && !o[:cfiles].empty?
  return emit_plan(o, facts, dialect, sys_inc, env, sources[0]) if o[:emit_c]

  # The backend (nfcxx's default): a freestanding program takes Path B on the hosts pb_fs_host names, the gcc backend
  # elsewhere; a hosted one takes Path B everywhere. An explicit --backend= is used as given.
  backend = o[:backend] || (o[:fs] && !pb_fs_host?(facts) ? "gcc" : "pathb")
  raise Ends, 2 unless %w[pathb gcc].include?(backend)
  # Hosted Path B on macOS and on Linux aarch64 adds the host's cflags (lib/pathb, the libc++ layout), which are not ported
  if !o[:fs] && (facts.value("uname") == "Darwin" || (facts.value("uname") == "Linux" && %w[aarch64 arm64].include?(facts.value("machine"))))
    raise Unported, "hosted #{facts.value('uname')} #{facts.value('machine')}: its Path B cflags are not ported"
  end
  # the gcc backend's C++ compile runs eccp (not ported); the C inputs of the gcc backend are compiled by gcc
  raise Unported, "the gcc backend for C++ sources (eccp and the host C compiler are not ported)" if backend == "gcc" && !o[:srcs].empty?
  # a hosted link (eccp's EH shim, sret thunks, libstdc++) is not ported; a hosted compile (-c) and a hosted C-only link are
  raise Unported, "hosted compile and link (no --freestanding)" if !o[:fs] && !o[:srcs].empty? && !o[:compile_only]
  raise Ends, 2 if backend == "pathb" && o[:fs] && !pb_fs_host?(facts)
  # -m options (the gcc -dM probe feeds only eccp) and -isystem (eccp only) reach no Path B or gcc command line
  build_plan(o, facts, env[:line], dialect, gnu, backend)
end

USAGE = "usage: nfcxx-freestanding.rb [--tabs] (--facts=FILE | --live=ROOT) -- ARG...".freeze

def main(argv)
  sep = argv.index("--")
  opts = sep ? argv[0...sep] : argv
  args = sep ? argv[(sep + 1)..] : []
  tabs = false
  facts_path = nil
  live_root = nil
  opts.each do |a|
    case a
    when "--tabs" then tabs = true
    when /\A--facts=(.*)\z/m then facts_path = Regexp.last_match(1)
    when /\A--live=(.*)\z/m then live_root = Regexp.last_match(1)
    else abort USAGE
    end
  end
  abort USAGE unless facts_path.nil? != live_root.nil?

  begin
    facts = facts_path ? Facts.new(facts_path) : LiveFacts.new(live_root, Dir.pwd)
    rows = begin
      plan(args, facts)
    rescue Ends => e
      [["STATUS", e.status.to_s]]
    end
    refused = rows.size == 1 && rows[0][0] == "STATUS" && rows[0][1] != "0"
    if tabs
      # the tabs form is a plan for nfcxx.rb: a refusal prints nothing, so the bash makes it
      if refused
        warn "refused (the bash makes it, status #{rows[0][1]})"
        return 3
      end
      rows.each { |r| $stdout.write("#{r.join("\t")}\n") unless r[0] == "STATUS" }
    else
      rows.each { |r| puts r.join(" ") }
    end
    0
  rescue Unported => e
    warn "unported: #{e.message}"
    3
  end
end

exit main(ARGV) if $PROGRAM_NAME == __FILE__
