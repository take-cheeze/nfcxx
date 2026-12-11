# frozen_string_literal: true
# Shared by the differential harnesses of the small native worlds (tests/bc2cpp/mrbbc_ssa_*.rb, mrbbc_quote_scan.rb,
# mrbbc_driver_tokens.rb): each runs a CRuby reference per case, then builds the program for the three value layouts and
# runs every case on each build. Their work is processes, so it spreads over the cores; the checks are unchanged.
#   MrbbcHarness.ruby(SCRIPT, *ARGS, **OPTS)  Open3.capture3 of the CRuby reference: reference_ruby.rb's fast start (no
#                                              Bundler re-resolve, no YJIT: ~10 ms a start instead of ~130 ms)
#   MrbbcHarness.map(ITEMS) { |item| ... }     ITEMS' results in order, the block run on BC2CPP_HARNESS_JOBS (default: one per
#                                              processor) threads; an exception is raised again for the first item that raised
#   MrbbcHarness.synchronize { ... }           a counter update from inside map's block
require 'etc'
require 'open3'
require_relative '../../bc2cpp/tools/script_world/reference_ruby'

module MrbbcHarness
  LOCK = Mutex.new

  def self.ruby(*args, **opts)
    env, prefix = ScriptWorldReferenceRuby.command(yjit: false)
    Open3.capture3(env, *prefix, *args, **opts)
  end

  def self.jobs = Integer(ENV.fetch('BC2CPP_HARNESS_JOBS', Etc.nprocessors.to_s))

  def self.map(items, &block)
    items = items.to_a
    results = Array.new(items.size)
    errors = Array.new(items.size)
    queue = Queue.new
    items.each_index { |i| queue << i }
    queue.close
    Array.new([jobs, items.size].min) do
      Thread.new do
        Thread.current.report_on_exception = false
        while (i = queue.pop)
          begin
            results[i] = block.call(items[i])
          rescue Exception => e # rubocop:disable Lint/RescueException -- re-raised in the caller's thread
            errors[i] = e
          end
        end
      end
    end.each(&:join)
    first = errors.compact.first
    raise first if first

    results
  end

  def self.synchronize(&) = LOCK.synchronize(&)
end
