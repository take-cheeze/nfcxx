#!/usr/bin/env ruby
# frozen_string_literal: true
# Writes the assembly cache's entries (PathbAsmCache, scripts/pathb-function-cache.rb) from an assembly file that the
# compiled pathb-ssa-build wrote: that helper has no hooks, so a first build left nothing for the first edit to restore.
# usage: pathb-asm-store.rb DIR FILE.ir|- FILE.s...   (DIR holds the translator's asm-keys)
# With FILE.ir, the functions that have an entry now are taken out of that copy of the IR: the driver's background run
# of the Ruby helper, which fills the SSA function cache, then converts only the functions a next build will lower.
# Exit status 0: the entries are stored (and the IR cut); 1: nothing was done.
# The driver's options that the cache is refused for cannot be given here (scripts/mrustc-monomir.sh passes none of
# them); the target and the chunked assembly are checked as PathbIncrementalBuild#asm_cache_usable? does.
require "rbconfig"
exit 1 unless RUBY_PLATFORM.include?("linux") && ENV["NFCXX_SSA_CHUNK_MB"].to_s.empty?
target = ENV["PATHB_QBE_TARGET"].to_s
exit 1 unless target == "amd64_sysv" || (target.empty? && RbConfig::CONFIG["host_cpu"] == "x86_64")

Fail = Class.new(StandardError) unless defined?(Fail)
require_relative "pathb-function-cache"
dir, ir, *files = ARGV
ir = nil if ir == "-"
ENV["NFCXX_ASM_CACHE"] = dir
begin
  # (a build in parts has an assembly file for each: a function is in one of them, and each file's labels are its own)
  cache = nil
  files.each do |file|
    cache = PathbAsmCache.open
    exit 1 unless cache&.store_file(File.read(file))
  end
  exit 1 unless cache
  if ir
    kept = cache.stored_names.to_h { |name| [%("#{name}"), true] }
    text = File.read(ir)
    File.write(ir, text.gsub(PathbFunctionCache::FUNCTION) { |body| kept[Regexp.last_match(1)] ? "" : body })
  end
rescue SystemCallError, Fail
  exit 1
end
