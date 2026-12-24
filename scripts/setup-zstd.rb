#!/usr/bin/env ruby
# Build zstd (the library of the release tarball) with the project's C compiler into build/zstd/<backend>/libzstd.a, with zstd.h
# and zstd's LICENSE beside it. nfcc compiles it: pathb (the default), qbe (NFCXX_BACKEND=qbe) or gcc (NFCXX_BACKEND=gcc).
#
# The tarball is zstd 1.5.7 of github.com/facebook/zstd. Its SHA-256 (published beside it) is checked before use, and a mismatch
# stops the build. The library is plain C here: no assembly, no threads, no formats older than zstd 0.8.
require "digest"
require "fileutils"
require "tmpdir"

$stdout.sync = true
VERSION = "1.5.7"
URL = "https://github.com/facebook/zstd/releases/download/v#{VERSION}/zstd-#{VERSION}.tar.gz"
SHA256 = "eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3"

def run!(*cmd)
  system(*cmd) or abort "setup-zstd: failed: #{cmd.grep(String).join(" ")}"
end

root = File.expand_path("..", __dir__)
backend = ENV["NFCXX_BACKEND"].to_s
backend = "pathb" if backend.empty?
dest = "#{root}/build/zstd/#{backend}"
tarball = "#{root}/build/zstd/zstd-#{VERSION}.tar.gz"

Dir.mktmpdir do |tmp|
  unless File.file?(tarball) && Digest::SHA256.file(tarball).hexdigest == SHA256
    run!("curl", "-fsSL", URL, "-o", "#{tmp}/zstd.tar.gz")
    got = Digest::SHA256.file("#{tmp}/zstd.tar.gz").hexdigest
    abort "setup-zstd: #{URL} has sha256 #{got}, expected #{SHA256}" unless got == SHA256
    FileUtils.mkdir_p(File.dirname(tarball))
    FileUtils.mv("#{tmp}/zstd.tar.gz", tarball)
  end
  run!("tar", "-xzf", tarball, "-C", tmp)
  src = "#{tmp}/zstd-#{VERSION}"
  files = Dir["#{src}/lib/{common,compress,decompress}/*.c"].sort
  objs = files.map { |f| "#{tmp}/#{File.basename(f, ".c")}.o" }
  # a few at a time: the largest file takes as long as most of the others together
  jobs = Queue.new
  files.zip(objs).sort_by { |f, _| -File.size(f) }.each { |j| jobs << j }
  failed = Queue.new
  Array.new(4) do
    Thread.new do
      while (f, o = (jobs.pop(true) rescue nil))
        failed << f unless system({ "NFCXX_BACKEND" => backend }, "#{root}/nfcc", "-c", f, "-o", o, "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0")
      end
    end
  end.each(&:join)
  abort "setup-zstd: cannot compile #{File.basename(failed.pop)}" unless failed.empty?

  FileUtils.rm_rf(dest)
  FileUtils.mkdir_p(dest)
  FileUtils.cp(["#{src}/lib/zstd.h", "#{src}/lib/zstd_errors.h", "#{src}/LICENSE"], dest)
  File.write("#{dest}/MANIFEST", <<~MANIFEST)
    name: zstd
    version: #{VERSION}
    backend: #{backend}
    source: #{URL}
    source-sha256: #{SHA256}
    license: BSD-3-Clause (LICENSE)
    files: libzstd.a zstd.h zstd_errors.h LICENSE MANIFEST
  MANIFEST
  run!("ar", "rcs", "#{dest}/libzstd.a", *objs)
end
puts "built #{dest}/libzstd.a (zstd #{VERSION})"
