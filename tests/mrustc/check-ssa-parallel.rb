#!/usr/bin/env ruby
# Exercise the same extension order as the Rust driver's -r option.
require_relative "../../scripts/pathb-ssa-parallel"

def optimize_ssa_functions(forms)
  forms.flat_map { |form| optimize_ssa_function(form) }
end

def optimize_ssa_function(form)
  return [form] if @function_cache.hit?(form)
  exit! 1 if @fail_worker && Process.pid != @parent

  [[form.first, Process.pid]]
end

exit unless Process.respond_to?(:fork)
ENV["NFCXX_SSA_JOBS"] = "2"
@parent = Process.pid
@function_cache = Object.new
def @function_cache.hit?(form) = form.first == 3

forms = Array.new(16) { |i| [i, ["bb"] + Array.new(200 + i, "instruction")] }
out = optimize_ssa_functions(forms)
abort "wrong order" unless out.map(&:first) == forms.map(&:first)
abort "cache hit changed" unless out[3].equal?(forms[3])
abort "worker did not run" unless out.any? { |_, pid| pid.is_a?(Integer) && pid != @parent }

@fail_worker = true
abort "worker failure lost a function" unless optimize_ssa_functions(forms) == forms.flat_map { |form| optimize_ssa_function(form) }
puts "ok   parallel SSA order, cache hits and serial fallback"
