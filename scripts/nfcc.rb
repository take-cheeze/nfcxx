#!/usr/bin/env ruby
# nfcc: the C driver, in Ruby (stage 8 of docs/notes/driver-port-plan.md). The decisions are scripts/driver-loop.rb's: its option
# loop, Path B, the compile and link commands, checked against the bash driver by tests/nfcc/loop-state.sh. This file does what
# the bash does at its start (the environment, the host's answers, the temporary directory, the backend choice) and then runs the
# commands the decisions name, including the bundle wrapper (--bundle-*: the driver again, then build/nfcbundle) and the CUDA
# driver wrapper (--cuda-driver=, a libcuda on the link line: the shim). The bash wrappers scripts/wrap.rb and
# scripts/wrap.rb are the reference for those (their decisions are checked by tests/nfcc/loop-state.sh).
#
#   ruby scripts/nfcc.rb ARG...

# The compile cache of the Ruby files (scripts/nfcxx-iseq-cache.rb). As nfcc, the helpers it starts (scripts/pathb-cc.rb and the
# stages it runs, scripts/pathb-ldrt.rb, ...) get the RUBYOPT that scripts/nfcxx.rb gives its own: --disable=gems (they use the
# standard library only, and RubyGems is most of a Ruby's start), without Bundler's -rbundler/setup, and the cache's -r.
require_relative "nfcxx-iseq-cache"
if $PROGRAM_NAME == __FILE__
  ENV["RUBYOPT"] = [*ENV["RUBYOPT"].to_s.split.reject { |opt| opt.match?(%r{\A-r\S*bundler/setup\z}) || opt == NfcxxIseqCacheOpt::RUBYOPT },
                    "--disable=gems", *NfcxxIseqCacheOpt.encoding(ENV["RUBYOPT"]), *NfcxxIseqCacheOpt::RUBYOPT].join(" ")
end

require "etc"
require "fileutils"
require "tmpdir"
require_relative "nfcc-args"
require_relative "nfcxx-pch"
require_relative "nfcxx-isa-macros"
require_relative "nfcxx-default-ld"
NfcxxDefaultLd.apply(ARGV, ENV, names_nfld: true) if $PROGRAM_NAME == __FILE__

ROOT = File.expand_path("..", __dir__)

$nfcc_front = true
require_relative "driver-loop"

# the output of a command, and whether it succeeded (stderr as given)
def capture_stdout(argv, err: File::NULL)
  out = IO.popen(argv, err: err, &:read)
  [out, $?.success?]
rescue SystemCallError
  ["", false]
end

# nfcc's start: the environment decides the backend, the host's answers are asked when needed (the version, the host preprocessor)
def front_setup(config)
  env = config[:env]
  maps = ARGV.grep(/\A-f(?:file|macro|debug)-prefix-map=./)   # (as scripts/nfcxx.rb)
  ENV["NFCXX_PREFIX_MAP"] = [*ENV["NFCXX_PREFIX_MAP"].to_s.split("\n"), *maps].join("\n") unless maps.empty?
  uname = Etc.uname
  host = ENV["NFCC_HOST_CC"].to_s
  host = "cc" if host.empty?
  env.root = ROOT
  env.cwd = Dir.pwd
  env.os = uname[:sysname]
  env.host = host
  $nfcc_tmp_dir = Dir.mktmpdir("nfcc")
  env.tmp = $nfcc_tmp_dir
  log = ENV["NFCXX_PATHB_LOG"].to_s
  env.pathb_log = log unless log.empty?
  edg = ENV["EDG_BUILD"].to_s
  env.edg_build = edg unless edg.empty?

  # the backend, as nfcc chooses it: Path B on x86-64 or arm64 Linux when the harness is built, else gcc
  backend = ENV["NFCXX_BACKEND"].to_s
  fallback = ENV["NFCXX_PATHB_FALLBACK"].to_s
  if backend.empty?
    cpfe = ENV["PATHB_CPFE"].to_s
    cpfe = File.join(ROOT, "build/pathb/cmake/bin/cpfe") if cpfe.empty?
    pathb_ready = uname[:sysname] == "Linux" && %w[x86_64 aarch64 arm64].include?(uname[:machine]) &&
                  File.executable?(cpfe) && File.executable?(File.join(ROOT, "scripts/pathb-cc.rb"))
    if pathb_ready
      backend = "pathb"
      fallback = "gcc" if fallback.empty?
      ENV["NFCXX_PATHB_FALLBACK"] = fallback
    elsif fallback == "none"
      abort("nfcc: NFCXX_PATHB_FALLBACK=none, and Path B is not built (scripts/setup-pathb.sh)")
    else
      backend = "gcc"
    end
  end
  config[:backend] = backend
  env.pathb_fallback = fallback == "gcc"
  config[:passthrough] = !ENV["NFCXX_GCC_PASSTHROUGH"].to_s.empty?
  gnu_out, _ok = capture_stdout(["gcc", "--version"], err: File::NULL)
  config[:host_gnu_gcc] = gnu_out.include?("Free Software Foundation")

  # the values nfcc asks the host or a helper for, when a command needs them
  env.ldrt = lambda do
    out = IO.popen([File.join(ROOT, "scripts/pathb-ldrt.rb")], &:read)
    abort("nfcc: scripts/pathb-ldrt.rb failed") if out.empty?
    out.sub(/\n+\z/, "")
  end
  env.dumpfullversion = lambda do
    out, ok = capture_stdout([host, "-dumpfullversion"])
    (ok ? out : "#{out}0\n").sub(/\n+\z/, "")
  end
  env.host_version_line = lambda do
    NfcxxQuery.host_line(host) # with "Free Software Foundation" for a gcc: Meson knows a compiler by it
  end
  env.isa_macros = ->(isa) { NfcxxIsaMacros.options(isa) }
  # -fshort-wchar: the host preprocessor shows a wide literal (the same options, as nfcc's pathb_reason runs it)
  env.wide_literal = lambda do |state, csrc|
    wide = File.join(env.tmp, "wide#{state.k}.i")
    ok = system(host, "-E", "-P", *state.gccf, *state.pp, "-x", "c", csrc, out: wide, err: File::NULL)
    next :failed unless ok

    File.foreach(wide).any? { |line| line.match?(/(^|[^A-Za-z0-9_"'])L["']/) }
  end

  # the bundle wrapper: the driver it runs again is this file; build/nfcbundle is "missing", "stale" (older than its source) or
  # "fresh"; when it is not fresh, ninja builds it (ninja_fails: the build failed)
  env.driver = File.join(ROOT, "scripts/nfcc.rb")
  tool = File.join(ROOT, "build/nfcbundle")
  source = File.join(ROOT, "tools/bundle/nfcbundle.cpp")
  env.bundle_tool = if !File.executable?(tool) then "missing"
                    elsif File.exist?(source) && File.mtime(source) > File.mtime(tool) then "stale"
                    else "fresh"
                    end
  env.ninja_fails = lambda do
    !system("ninja", "-C", File.join(ROOT, "tools/bundle"), out: File::NULL)
  end

  # the CUDA driver wrapper: the environment's home, the machine, and the shim, which scripts/cuda-driver-shim.rb builds for the
  # headers of the home (the wrapper asks only when its other checks pass)
  env.cuda_home = ENV["CUDA_HOME"].to_s
  env.cuda_driver_env = ENV["NFCXX_CUDA_DRIVER"].to_s.empty? ? "auto" : ENV["NFCXX_CUDA_DRIVER"]
  env.machine = uname[:machine]
  env.shim = lambda do |include_dir|
    out, ok = capture_stdout([File.join(ROOT, "scripts/cuda-driver-shim.rb"), include_dir], err: [:child, :out])
    text = out.sub(/\n+\z/, "")
    ok ? [text, nil] : [nil, text]
  end
end

# nfcc's commands and file operations, run for the decisions of driver-loop.rb
class NfccEffects
  # the command's status; a command that cannot be started has the status 127, as in the shell
  def run(argv, environment)
    $stdout.flush
    $stderr.flush
    argv = compiled_stage(gcc_lto(argv))
    ok = environment ? system(environment, *argv) : system(*argv)
    return 0 if ok

    status = $?
    status.exitstatus || (128 + status.termsig.to_i)
  end

  def copy(from, to)
    FileUtils.cp(from, to)
    0
  rescue SystemCallError
    raise PathbExit.new(1)
  end

  def cat(path)
    $stdout.write(File.binread(path))
    0
  rescue SystemCallError
    raise PathbExit.new(1)
  end

  def stdin_to(path)
    File.binwrite(path, $stdin.binmode.read)
    0
  rescue SystemCallError
    raise PathbExit.new(1)
  end

  def symlink(target, path)
    File.symlink(target, path)
    0
  rescue SystemCallError
    raise PathbExit.new(1)
  end

  # -flto on Path B with sources on a link's command line: their temporaries are slim unless the command or the environment
  # chose (driver-loop.rb, link_mode). Returns whether this set the mode.
  def lto_slim_auto(state)
    return false unless ENV["NFCXX_LTO"] == "1" && ENV["NFCXX_LTO_SLIM"].to_s.empty? && state.backend == "pathb" &&
                        state.inputs.any? { |e| e.start_with?("c:") }
    ENV["NFCXX_LTO_SLIM"] = "1"
    true
  end

  def lto_slim_off
    ENV["NFCXX_LTO_SLIM"] = "0"
  end

  # scripts/pathb-cc.rb as its compiled helper (scripts/nfcxx-mrbbc.rb), when one is built and fresh: the same compile without
  # a second Ruby start (about 65 ms a file). Otherwise the script, as given.
  PATHB_CC_SCRIPT = File.join(ROOT, "scripts", "pathb-cc.rb")
  def compiled_stage(argv)
    return argv unless argv[0] == PATHB_CC_SCRIPT
    require_relative "nfcxx-mrbbc"
    exe = NfcxxMrbbc.exe("pathb-cc")
    exe ? [exe, *argv.drop(1)] : argv
  rescue NfcxxMrbbc::Unavailable => e
    raise unless ENV["NFCXX_PATHB_CC_BACKEND"].to_s == "auto" || ENV["NFCXX_PATHB_CC_BACKEND"].to_s.empty?
    argv
  end

  # -flto on the gcc backend (docs/notes/pathb-lto.md, "The gcc backend"): the C is gcc's to compile, so the option is gcc's
  # own. A compile gets -flto (with the object's code too unless -fno-fat-lto-objects was given), a link -flto=auto, and
  # -fno-lto at a link takes the objects' own code. Added here, to the command as it runs, because the option loop keeps the
  # harmless -f options away from gcc (gccplain).
  def gcc_lto(argv)
    lto = ENV["NFCXX_LTO"].to_s
    return argv unless argv[0] == "gcc" && !lto.empty? && (argv & %w[-E -M -MM]).empty?
    compile = argv.include?("-c") || argv.include?("-S")
    if lto == "1" && compile then [*argv, "-flto", ENV["NFCXX_LTO_SLIM"] == "1" ? "-fno-fat-lto-objects" : "-ffat-lto-objects"]
    elsif lto == "1" then [*argv, "-flto=auto"]
    elsif !compile && argv.any? { |a| a.end_with?(".o") } then [*argv, "-fno-lto"]
    else argv
    end
  end

  # -flto (NFCXX_LTO=1, docs/notes/pathb-lto.md): the Path B link command, where the objects and archive members that carry
  # their unit's IR are replaced by one object compiled from the merged module (scripts/pathb-lto.rb); as given when that
  # step fails.
  def lto_link(objs, env)
    return objs unless ENV["NFCXX_LTO"] == "1" && objs.any? { |f| f.end_with?(".o", ".a") }

    $stdout.flush
    $stderr.flush
    out, ok = capture_stdout([RbConfig.ruby, File.join(ROOT, "scripts/pathb-lto.rb"), "--dir=#{env.tmp}/lto", "--", *objs], err: $stderr)
    raise PathbExit.new(1) if !ok && $?.exitstatus == 1   # a slim object (-fno-fat-lto-objects) whose IR did not compile
    ok && !out.empty? ? out.split("\n") : objs
  end

  # exec: the process is replaced, so the temporary directory goes first
  def exec(argv)
    $stdout.flush
    FileUtils.rm_rf($nfcc_tmp_dir) if $nfcc_tmp_dir
    Kernel.exec(*argv)
  end
end

def front_main(argv)
  main(argv)
ensure
  FileUtils.rm_rf($nfcc_tmp_dir) if $nfcc_tmp_dir
end

if $PROGRAM_NAME == __FILE__
  $nfcc_setup = ->(config) { front_setup(config) }
  $nfcc_effects = NfccEffects.new
  argv = ARGV.dup
  # -flto[=VALUE] / -fno-lto (the last wins): link-time optimization on Path B (docs/notes/pathb-lto.md), exported as NFCXX_LTO
  # for scripts/pathb-cc.rb and the link. -flto=VALUE is read as -flto (the value is gcc's partitioning, which there is none of).
  lto_flag = argv.reverse.find { |a| a == "-flto" || a.start_with?("-flto=") || a == "-fno-lto" }
  ENV["NFCXX_LTO"] = lto_flag == "-fno-lto" ? "0" : "1" if lto_flag
  ENV["NFCXX_LTO_MODE"] = lto_flag == "-flto=thin" ? "thin" : "full" if lto_flag && lto_flag != "-fno-lto"   # -flto=thin: no merge
  # -fno-fat-lto-objects / -ffat-lto-objects (the last wins): slim objects, the IR and no code (NFCXX_LTO_SLIM)
  slim_flag = argv.reverse.find { |a| a == "-fno-fat-lto-objects" || a == "-ffat-lto-objects" }
  ENV["NFCXX_LTO_SLIM"] = slim_flag == "-fno-fat-lto-objects" ? "1" : "0" if slim_flag
  argv = argv.map { |a| a.start_with?("-flto=") ? "-flto" : a }
  # -x c-header (scripts/nfcxx-pch.rb): the header compiled as a source, and a stand-in for the .gch
  if (header = NfcxxPch.plan(argv))
    exit NfcxxPch.run([RbConfig.ruby, __FILE__], header)
  end
  # .hs inputs (docs/notes/haskell.md): MicroHs translates them to C first; the rest of nfcc sees only C
  require_relative "nfcc-hs"
  hs_tmp = nil
  if NfccHs.wanted?(argv)
    hs_tmp = Dir.mktmpdir("nfcc-hs")
    at_exit { FileUtils.rm_rf(hs_tmp) }
    begin
      argv = NfccHs.rewrite(argv, hs_tmp)
    rescue NfccHs::Failed => e
      $stderr.puts e.message unless e.message.empty?
      exit e.status
    end
  end
  rc = front_main(argv)
  $stdout.flush
  exit(rc) if rc != 0
end
