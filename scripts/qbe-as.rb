#!/usr/bin/env ruby
# frozen_string_literal: true
#
# The x86-64, arm64 and riscv64 assembler NFCXX_PATHB_AS=qbe-as uses (tools/qbe-as). Prints its path, building it with the host C++
# compiler (CXX) first when it is missing or older than a source.
#   --lib     the shared library qbemir loads (tools/qbe-as/libqbe-as.h) in place of the command
#   --out=DIR in DIR (build/qbe-as), for another machine's CXX
#   --quiet   print nothing
require "fileutils"
require "tmpdir"

root = File.expand_path("..", __dir__)
lib = ARGV.include?("--lib")
all = Dir.glob("#{root}/tools/qbe-as/*.{cpp,h}").sort
out = ARGV.grep(/\A--out=./).last.to_s.delete_prefix("--out=").then { |d| d.empty? ? "#{root}/build/qbe-as" : File.expand_path(d) }
name = lib ? "libqbe-as.so" : "qbe-as"
bin = "#{out}/#{name}"
if !File.file?(bin) || all.any? { |s| File.mtime(s) > File.mtime(bin) }
  srcs = all.grep(/\.cpp\z/).reject { |s| File.basename(s) == (lib ? "main.cpp" : "lib.cpp") }
  # the C++ runtime inside and hidden: neither the host's nor that of the code it runs is involved
  flags = lib ? %W[-shared -fPIC -static-libstdc++ -static-libgcc -Wl,--version-script=#{root}/tools/qbe-as/lib.map] : []
  FileUtils.mkdir_p(out)
  Dir.mktmpdir("tmp", out) do |tmp|
    cxx = ENV["CXX"].to_s.empty? ? "c++" : ENV["CXX"]
    system(*cxx.split, "-O2", "-std=c++17", *flags, *srcs, "-o", "#{tmp}/#{name}") or exit(1)
    File.rename("#{tmp}/#{name}", bin)
  end
end
puts bin unless ARGV.include?("--quiet")
