#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Path B's own code generator for x86-64 and arm64 (tools/pathb-cg, docs/notes/pathb-cg.md). Prints its path, building it with the host C++ compiler
# (CXX) first when it is missing or older than a source. Several at once build it once. A build that fails leaves FILE.failed, which
# scripts/pathb-cc.rb looks at.
#   --quiet   print nothing
require "fileutils"
require "tmpdir"

root = File.expand_path("..", __dir__)
all = Dir.glob("#{root}/tools/pathb-cg/*.{cpp,h}").sort
out = "#{root}/build/pathb-cg"
bin = "#{out}/pathb-cg"
stale = -> { !File.file?(bin) || all.any? { |s| File.mtime(s) > File.mtime(bin) } }
if stale.call
  FileUtils.mkdir_p(out)
  File.open("#{out}/.lock", "w") do |lock|
    lock.flock(File::LOCK_EX)
    next unless stale.call # another one built it meanwhile

    Dir.mktmpdir("tmp", out) do |tmp|
      cxx = (ENV["CXX"].to_s.empty? ? "c++" : ENV["CXX"]).split
      srcs = all.grep(/\.cpp\z/)
      objs = srcs.map { |s| "#{tmp}/#{File.basename(s, '.cpp')}.o" }
      ok = srcs.zip(objs).map { |s, o| Thread.new { system(*cxx, "-O2", "-std=c++17", "-c", s, "-o", o) } }.map(&:value).all?
      static = RUBY_PLATFORM.include?("darwin") ? [] : %w[-static-libstdc++ -static-libgcc] # (Apple's clang has neither)
      unless ok && system(*cxx, *static, *objs, "-o", "#{tmp}/pathb-cg")
        FileUtils.touch("#{bin}.failed")
        exit(1)
      end
      File.rename("#{tmp}/pathb-cg", bin)
      FileUtils.rm_f("#{bin}.failed")
    end
  end
end
puts bin unless ARGV.include?("--quiet")
