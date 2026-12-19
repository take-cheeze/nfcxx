#!/usr/bin/env ruby
# frozen_string_literal: true
#
# The runtime --target=csky links after its objects (lib/csky: the atomics and __dso_handle). Prints the path of
# libnfcxxcsky.a, building it with csky-elf-gcc (CSKY_PREFIX) first when it is missing or older than a source.
require "fileutils"
require "tmpdir"

root = File.expand_path("..", __dir__)
prefix = ENV["CSKY_PREFIX"].to_s.empty? ? "csky-elf-" : ENV["CSKY_PREFIX"]
srcs = Dir.glob("#{root}/lib/csky/*.c").sort
out = "#{root}/build/csky"
lib = "#{out}/libnfcxxcsky.a"
if !File.file?(lib) || srcs.any? { |s| File.mtime(s) > File.mtime(lib) }
  FileUtils.mkdir_p(out)
  Dir.mktmpdir("tmp", out) do |tmp|
    objs = srcs.map do |s|
      o = "#{tmp}/#{File.basename(s, ".c")}.o"
      system("#{prefix}gcc", "-mcpu=ck803", "-Os", "-ffunction-sections", "-fdata-sections", "-c", s, "-o", o) or exit(1)
      o
    end
    system("#{prefix}ar", "rcs", "#{tmp}/lib.a", *objs) or exit(1)
    File.rename("#{tmp}/lib.a", lib)
  end
end
puts lib
