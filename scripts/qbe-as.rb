#!/usr/bin/env ruby
# frozen_string_literal: true
#
# The x86-64 assembler NFCXX_PATHB_AS=qbe-as uses (tools/qbe-as). Prints its path, building it with the host C++
# compiler (CXX) first when it is missing or older than a source.
require "fileutils"
require "tmpdir"

root = File.expand_path("..", __dir__)
srcs = Dir.glob("#{root}/tools/qbe-as/*.{cpp,h}").sort
out = "#{root}/build/qbe-as"
bin = "#{out}/qbe-as"
if !File.file?(bin) || srcs.any? { |s| File.mtime(s) > File.mtime(bin) }
  FileUtils.mkdir_p(out)
  Dir.mktmpdir("tmp", out) do |tmp|
    cxx = ENV["CXX"].to_s.empty? ? "c++" : ENV["CXX"]
    system(*cxx.split, "-O2", "-std=c++17", *srcs.grep(/\.cpp\z/), "-o", "#{tmp}/qbe-as") or exit(1)
    File.rename("#{tmp}/qbe-as", bin)
  end
end
puts bin unless ARGV.include?("--quiet")
