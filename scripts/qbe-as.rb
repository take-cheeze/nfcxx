#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Path B's assembler (tools/qbe-as). Prints its path, building it with the host C++ compiler (CXX) first when it is missing or older
# than a source. Several at once build it once. A build that fails leaves FILE.failed, which scripts/pathb-cc.rb looks at.
#   --lib     the shared library (tools/qbe-as/libqbe-as.h) in place of the command
#   --out=DIR in DIR (build/qbe-as), for another machine's CXX
#   --quiet   print nothing
require "fileutils"
require "tmpdir"

root = File.expand_path("..", __dir__)
lib = ARGV.include?("--lib")
all = Dir.glob("#{root}/tools/qbe-as/*.{cpp,h}").sort << "#{root}/be/nfcxx_repro.h"
out = ARGV.grep(/\A--out=./).last.to_s.delete_prefix("--out=").then { |d| d.empty? ? "#{root}/build/qbe-as" : File.expand_path(d) }
name = lib ? "libqbe-as.so" : "qbe-as"
bin = "#{out}/#{name}"
stale = -> { !File.file?(bin) || all.any? { |s| File.mtime(s) > File.mtime(bin) } }
if stale.call
  srcs = all.grep(/\.cpp\z/).reject { |s| File.basename(s) == (lib ? "main.cpp" : "lib.cpp") }
  # the C++ runtime inside and hidden: neither the host's nor that of the code it runs is involved
  # (macOS has one C++ runtime, the system's)
  mac = RUBY_PLATFORM.include?("darwin") && ENV["CXX"].to_s !~ /linux/
  flags = if !lib then []
          elsif mac then %w[-shared -fPIC -Wl,-exported_symbol,_qbe_as_object]
          else %W[-shared -fPIC -static-libstdc++ -static-libgcc -Wl,--version-script=#{root}/tools/qbe-as/lib.map]
          end
  FileUtils.mkdir_p(out)
  File.open("#{out}/.lock", "w") do |lock|
    lock.flock(File::LOCK_EX)
    next unless stale.call # another one built it meanwhile

    Dir.mktmpdir("tmp", out) do |tmp|
      cxx = (ENV["CXX"].to_s.empty? ? "c++" : ENV["CXX"]).split
      objs = srcs.map { |s| "#{tmp}/#{File.basename(s, '.cpp')}.o" }
      fpic = lib ? %w[-fPIC] : []
      ok = srcs.zip(objs).map { |s, o| Thread.new { system(*cxx, "-O2", "-std=c++17", *fpic, "-c", s, "-o", o) } }.map(&:value).all?
      unless ok && system(*cxx, *flags, *objs, "-o", "#{tmp}/#{name}")
        FileUtils.touch("#{bin}.failed")
        exit(1)
      end
      File.rename("#{tmp}/#{name}", bin)
      FileUtils.rm_f("#{bin}.failed")
    end
  end
end
puts bin unless ARGV.include?("--quiet")
