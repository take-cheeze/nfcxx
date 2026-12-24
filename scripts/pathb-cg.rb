#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Path B's own code generator (tools/pathb-cg, docs/notes/pathb-cg.md): QBE's IL to assembly. Prints its path, building it with the host C++ compiler
# (CXX) first when it is missing or older than a source. Several at once build it once. A build that fails leaves FILE.failed, which
# scripts/pathb-cc.rb looks at.
#   --quiet   print nothing
# What turns IL into assembly finds its generator here: qbe=${QBE:-$(ruby "$root/scripts/pathb-cg.rb")} in a shell script, and
# require "pathb-cg", ENV.fetch("QBE") { PathbCg.path } in Ruby. It takes QBE's arguments.
module PathbCg
  ROOT = File.expand_path("..", __dir__)
  OUT = "#{ROOT}/build/pathb-cg"
  BIN = "#{OUT}/pathb-cg"

  module_function

  def sources = Dir.glob("#{ROOT}/tools/pathb-cg/*.{cpp,h}").sort

  def stale? = !File.file?(BIN) || sources.any? { |s| File.mtime(s) > File.mtime(BIN) }

  # What compiles the IL in this environment (scripts/pathb-ssa-build chooses so): the files a cache of its output depends on. A QBE that is
  # there compiles what pathb-cg refuses.
  def used
    qbe = "#{ROOT}/build/qbe/qbe"
    return [ENV["NFCXX_QBE"]] unless ENV["NFCXX_QBE"].to_s.empty?
    return [qbe] if ENV["NFCXX_PATHB_CODEGEN"] == "qbe"

    File.executable?(qbe) ? [BIN, qbe] : [BIN]
  end

  # The executable's path, built when needed; a build that fails ends the program (the compiler has said why).
  def path
    build || abort("pathb-cg: tools/pathb-cg cannot be built (it needs a C++17 compiler: CXX, or c++)")
  end

  # The path, or nil when it cannot be built.
  def build
    return BIN unless stale?

    require "fileutils"   # (here: a caller that only asks for the path starts faster)
    require "tmpdir"
    FileUtils.mkdir_p(OUT)
    File.open("#{OUT}/.lock", "w") do |lock|
      lock.flock(File::LOCK_EX)
      next BIN unless stale? # another one built it meanwhile

      Dir.mktmpdir("tmp", OUT) { |tmp| compile(tmp) }
    end
  end

  def compile(tmp)
    cxx = (ENV["CXX"].to_s.empty? ? "c++" : ENV["CXX"]).split
    srcs = sources.grep(/\.cpp\z/)
    objs = srcs.map { |s| "#{tmp}/#{File.basename(s, '.cpp')}.o" }
    # (nothing of the compiler's goes to the standard output, which is a caller's value)
    ok = srcs.zip(objs).map { |s, o| Thread.new { system(*cxx, "-O2", "-std=c++17", "-c", s, "-o", o, out: :err) } }.map(&:value).all?
    static = RUBY_PLATFORM.include?("darwin") ? [] : %w[-static-libstdc++ -static-libgcc] # (Apple's clang has neither)
    unless ok && system(*cxx, *static, *objs, "-o", "#{tmp}/pathb-cg", out: :err)
      FileUtils.touch("#{BIN}.failed")
      return nil
    end
    File.rename("#{tmp}/pathb-cg", BIN)
    FileUtils.rm_f("#{BIN}.failed")
    BIN
  end
end

if $PROGRAM_NAME == __FILE__
  bin = PathbCg.path
  puts bin unless ARGV.include?("--quiet")
end
