#!/usr/bin/env ruby
# Build the baked bc2cpp command with nfcxx's C++ runtime. Its Ruby sources run as mruby bytecode;
# this is the runner, not the experimental bc2cpp-self AOT build.
# BC2CPP_RPG_DIR / BC2CPP_WORLD_ROOT: an existing world; otherwise fetch the test world's pin.
# BC2CPP_RUNNER_CXX: C++ compiler (default nfcxx); NFCXX_BACKEND: nfcxx backend (default gcc).
# BC2CPP_RUNNER_BUILD_DIR: override the build directory; BC2CPP_BUILD_JOBS: rake jobs (default 8).
require_relative "setup-common"
include SetupCommon

# Reuse the world's pinned fetch function and keep its diagnostics off stdout.
TO_STDERR = { out: :err }.freeze
FETCH_WORLD = <<~'BASH'
  set -euo pipefail
  root=$1
  . "$root/tests/bc2cpp/fetch.sh"
  bc2cpp_fetch >&2
  printf '%s\n' "$bc2cpp_root"
BASH

root = root_of(__FILE__)
if ENV["BC2CPP_WORLD_ROOT"].to_s.empty?
  world = chomp_all(capture!("bash", "-c", FETCH_WORLD, "setup-bc2cpp", root))
else
  world = File.expand_path(ENV["BC2CPP_WORLD_ROOT"])
  die("setup-bc2cpp: no directory #{ENV['BC2CPP_WORLD_ROOT']}") unless File.directory?(world)
end

must("git", "-C", root, "submodule", "update", "--init", "--depth", "1", "bc2cpp/3rd/prism", "bc2cpp/3rd/rbs", **TO_STDERR)
ENV["NFCXX_BACKEND"] = env_or("NFCXX_BACKEND", "gcc")
out = env_or("BC2CPP_RUNNER_BUILD_DIR", "#{root}/build/bc2cpp-runner-#{ENV['NFCXX_BACKEND']}")
must("mkdir", "-p", out)
out = File.expand_path(out)
lock = nil
if command?("flock")
  lock = File.open("#{out}/.lock", "w")
  lock.flock(File::LOCK_EX)
end

build_log = "#{out}/build.log"
built = begin
  run({ "LD" => nil, "BC2CPP_WORLD_ROOT" => world,
        "BC2CPP_RUNNER_CXX" => env_or("BC2CPP_RUNNER_CXX", "#{root}/nfcxx"), "BC2CPP_RUNNER_OPT" => "1",
        "MRUBY_CONFIG" => "#{root}/bc2cpp/host-libs/mruby-bc2cpp-runner/build_config.rb",
        "MRUBY_BUILD_DIR" => out },
      "rake", "-j#{env_or('BC2CPP_BUILD_JOBS', '8')}", "all", "#{out}/bc2cpp-runner/lib/libmruby.flags.mak",
      chdir: "#{world}/3rd/mruby", out: build_log, err: [:child, :out])
rescue SystemCallError
  nil
end
unless built&.success?
  File.readlines(build_log).last(30).each { |line| $stderr.print line } if File.exist?(build_log)
  die("setup-bc2cpp: build failed; log: #{build_log}")
end
puts "#{out}/bc2cpp-runner/bin/mruby"
