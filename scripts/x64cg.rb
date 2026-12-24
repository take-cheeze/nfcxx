#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Path B's own x86-64 code generator (tools/x64cg, docs/notes/pathb-x64cg.md). Prints its path, building it with the host C++ compiler
# (CXX) first when it is missing or older than a source. Several at once build it once. A build that fails leaves FILE.failed, which
# scripts/pathb-cc.rb looks at.
#   --quiet   print nothing
require "fileutils"
require "tmpdir"

root = File.expand_path("..", __dir__)
all = Dir.glob("#{root}/tools/x64cg/*.{cpp,h}").sort
out = "#{root}/build/x64cg"
bin = "#{out}/x64cg"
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
      unless ok && system(*cxx, "-static-libstdc++", "-static-libgcc", *objs, "-o", "#{tmp}/x64cg")
        FileUtils.touch("#{bin}.failed")
        exit(1)
      end
      File.rename("#{tmp}/x64cg", bin)
      FileUtils.rm_f("#{bin}.failed")
    end
  end
end
puts bin unless ARGV.include?("--quiet")
