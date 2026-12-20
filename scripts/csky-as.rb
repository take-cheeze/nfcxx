#!/usr/bin/env ruby
# frozen_string_literal: true
#
# The assembler --target=csky uses (tools/csky-as). Prints its path, building it with the host C++ compiler (CXX)
# first when it is missing or older than a source.
require "fileutils"
require "tmpdir"

root = File.expand_path("..", __dir__)
srcs = Dir.glob("#{root}/tools/csky-as/*.{cpp,h}").sort
out = "#{root}/build/csky"
bin = "#{out}/csky-as"
if !File.file?(bin) || srcs.any? { |s| File.mtime(s) > File.mtime(bin) }
  FileUtils.mkdir_p(out)
  Dir.mktmpdir("tmp", out) do |tmp|
    cxx = ENV["CXX"].to_s.empty? ? "c++" : ENV["CXX"]
    system(*cxx.split, "-O2", "-std=c++17", *srcs.grep(/\.cpp\z/), "-o", "#{tmp}/csky-as") or exit(1)
    File.rename("#{tmp}/csky-as", bin)
  end
end
puts bin unless ARGV.include?("--quiet")
