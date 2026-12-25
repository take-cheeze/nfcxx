#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Path B's compiler in process (tools/pathb-jit, docs/notes/pathb-jit.md): IL to machine code in memory. Builds, with the host C++
# compiler (CXX), what is missing or older than a source, and prints the directory:
#   build/pathb-jit/libpathb-jit.so   the library (pathb-jit.h), which exports pathb_jit_* (and GDB's __jit_debug_*): lib/eval loads it (NFCEVAL_JIT=pathb)
#   build/pathb-jit/libpathb-jit.a    the same for a static link: g++ ... libpathb-jit.a -ldl -lpthread
#   build/pathb-jit/pathb-jit         runs IL files
#   build/pathb-jit/libnfcxxld.so     Path B's support library (be/nfcxx_ldrt.c: long double, __int128) for the code to call
# A cross compiler as CXX and CC builds for its machine (x86-64, AArch64 or RISC-V) in build/pathb-jit-MACHINE.
# On macOS (arm64) with the same names, and PATHB_JIT_MACHO=1 with AArch64 Linux's cross compiler is a build for the tests (build/pathb-jit-aarch64-macho):
# with macOS's objects and calling convention.
#   --quiet   print nothing
require "digest"
require "etc"
require "fileutils"
require "tmpdir"

module PathbJit
  ROOT = File.expand_path("..", __dir__)
  CXX = (ENV["CXX"].to_s.empty? ? "c++" : ENV["CXX"]).split
  CC = (ENV["CC"].to_s.empty? ? "cc" : ENV["CC"]).split
  MACHINE = `#{CXX.join(" ")} -dumpmachine`[/\A[^-]+/].to_s
  HOST = `uname -m`.strip
  MAC = `uname -s`.strip == "Darwin"
  MACHO = !MAC && ENV["PATHB_JIT_MACHO"] == "1"
  OUT = "#{ROOT}/build/pathb-jit#{MACHINE == HOST ? "" : "-#{MACHINE}"}#{"-macho" if MACHO}"
  FILES = %w[libpathb-jit.so libpathb-jit.a pathb-jit libnfcxxld.so].map { |f| "#{OUT}/#{f}" }
  SOURCES = Dir.glob("#{ROOT}/tools/{pathb-cg,qbe-as,pathb-jit}/*.{cpp,h,map}").sort

  module_function

  def stale?
    made = FILES.map { |f| File.file?(f) ? File.mtime(f) : (return true) }.min
    (SOURCES + ["#{ROOT}/be/nfcxx_ldrt.c", __FILE__]).any? { |s| File.mtime(s) > made }
  end

  def build
    abort "pathb-jit: no loader for #{MACHINE}" unless (MAC ? %w[arm64 aarch64] : MACHO ? %w[aarch64] : %w[x86_64 aarch64 riscv64]).include?(MACHINE)
    FileUtils.mkdir_p(OUT)
    File.open("#{OUT}/.lock", "w") do |lock|
      lock.flock(File::LOCK_EX)
      Dir.mktmpdir("tmp", OUT) { |tmp| compile(tmp) } if stale? # (another one may have built it meanwhile)
    end
    OUT
  end

  def run(*cmd) = system(*cmd, out: :err) || abort("pathb-jit: failed: #{cmd.join(" ")}")

  # An object for each source, kept: made again when the source, a header or this file is newer.
  def objects
    # (the code cache holds what this build makes: its key has the sources)
    id = Digest::SHA256.hexdigest(SOURCES.map { |s| File.read(s) }.join)[0, 32]
    FileUtils.mkdir_p("#{OUT}/o")
    headers = (SOURCES.grep(/\.h\z/) + [__FILE__]).map { |s| File.mtime(s) }.max
    srcs = SOURCES.grep(/\.cpp\z/).reject { |s| s.end_with?("/pathb-cg/main.cpp", "/qbe-as/main.cpp") }
    objs = srcs.to_h { |s| [s, "#{OUT}/o/#{s.split("/").last(2).join("-").delete_suffix(".cpp")}.o"] }
    queue = Queue.new
    objs.each do |s, o|
      cache = s.end_with?("/pathb-jit/cache.cpp")
      next if !cache && File.file?(o) && File.mtime(o) > [headers, File.mtime(s)].max

      queue << [*CXX, "-O2", "-g1", "-std=c++17", "-fPIC", "-fvisibility=hidden", "-DPATHB_JIT", *("-DPATHB_JIT_MACHO" if MAC || MACHO), *("-DPATHB_JIT_BUILD=\"#{id}\"" if cache), "-c", s, "-o", o]
    end
    keep = "#{OUT}/o/keep-new.o" # (the static library leaves the program's new and delete alone)
    alloc = "#{ROOT}/tools/pathb-cg/alloc.cpp"
    unless File.file?(keep) && File.mtime(keep) > [headers, File.mtime(alloc)].max
      queue << [*CXX, "-O2", "-std=c++17", "-fPIC", "-fvisibility=hidden", "-DPATHB_KEEP_NEW", "-c", alloc, "-o", keep]
    end
    queue.close
    Array.new([Etc.nprocessors, 8].min) { Thread.new { while (cmd = queue.pop) do run(*cmd) end } }.each(&:join)
    objs
  end

  def link(tmp, main, objs, lib)
    # The C++ runtime inside, as neither the host's nor the one of the code is involved; but the unwinder is the process's, which the code's
    # frames are registered with.
    run(*CXX, "-shared", "-static-libstdc++", "-Wl,--version-script=#{ROOT}/tools/pathb-jit/lib.map", *objs, "-o", "#{tmp}/libpathb-jit.so", "-ldl", "-lpthread")
    # one object, whose names other than pathb_jit_* are its own
    run(*CXX, "-r", "-nostdlib", "-Wl,--force-group-allocation", *lib, "-o", "#{tmp}/all.o")
    prefix = MACHINE == HOST ? "" : "#{MACHINE}-linux-gnu-"
    run("#{prefix}objcopy", "--wildcard", "--keep-global-symbol=pathb_jit_*", "--keep-global-symbol=__jit_debug_*", "#{tmp}/all.o")
    run("#{prefix}ar", "rcs", "#{tmp}/libpathb-jit.a", "#{tmp}/all.o")
    run(*CXX, "-static-libstdc++", "-rdynamic", main, *objs, "-o", "#{tmp}/pathb-jit", "-ldl", "-lpthread")
  end

  # (the C++ runtime is the system's)
  def link_mac(tmp, main, objs, lib)
    File.write("#{tmp}/names", "_pathb_jit_*\n___jit_debug_*\n")
    names = "-Wl,-exported_symbols_list,#{tmp}/names"
    # The library keeps the process's new and delete, as the static one does: libc++ is a library of its own there, which frees with its delete what
    # code inlined here took with new (a string that grows), and a new of ours that the library does not export is not the one libc++ calls.
    run(*CXX, "-dynamiclib", names, *lib, "-o", "#{tmp}/libpathb-jit.so", "-Wl,-install_name,#{OUT}/libpathb-jit.so")
    run(*CXX, "-r", "-nostdlib", *lib, "-o", "#{tmp}/all.o") # (which makes the hidden names its own)
    run("ar", "rcs", "#{tmp}/libpathb-jit.a", "#{tmp}/all.o")
    run(*CXX, main, *objs, "-o", "#{tmp}/pathb-jit")
  end

  def compile(tmp)
    objs = objects
    run(*CC, "-O2", "-w", "-fno-strict-aliasing", "-fPIC", "-shared", "-o", "#{tmp}/libnfcxxld.so", "#{ROOT}/be/nfcxx_ldrt.c", "-lm")
    main = objs.delete("#{ROOT}/tools/pathb-jit/main.cpp")
    lib = objs.reject { |s, _| s.end_with?("/alloc.cpp") }.values + ["#{OUT}/o/keep-new.o"]
    MAC ? link_mac(tmp, main, objs.values, lib) : link(tmp, main, objs.values, lib)
    FILES.each { |f| File.rename("#{tmp}/#{File.basename(f)}", f) }
  end
end

if $PROGRAM_NAME == __FILE__
  PathbJit.build if PathbJit.stale?
  puts PathbJit::OUT unless ARGV.include?("--quiet")
end
