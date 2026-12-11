#!/usr/bin/env ruby
# frozen_string_literal: true

# Sets the weights of tests/bc2cpp/worlds-mrbbc.list from measured world times. tests/bc2cpp/run_worlds.rb --jobs starts the
# worlds heaviest first from one queue (and --shard deals them to shards by weight), so a weight is the world's seconds on a
# CI runner. Input: logs holding run_worlds.rb's "== world timings" table (an mrbbc-worlds job's log, or a local run's), e.g.
#
#   gh api repos/OWNER/nfcxx/actions/jobs/JOB/logs > logs/JOB.log   # a few runs' mrbbc-worlds jobs
#   ruby scripts/ci/rebalance_worlds.rb [--jobs 4] [--dry-run] logs/*.log
#
# As in rebalance_checks.rb, runners differ in speed, so t(world, log) is fitted as weight(world) * speed(log) by alternating
# medians. A world with no timing keeps its weight. Prints the modelled wall time of the queue (and of --shard N/M) before
# and after.
require 'optparse'

jobs = 4
dry_run = false
list = File.expand_path('../../tests/bc2cpp/worlds-mrbbc.list', __dir__)
OptionParser.new do |o|
  o.on('--jobs N', Integer) { |v| jobs = v }
  o.on('--dry-run', 'print the balance, leave the list') { dry_run = true }
  o.on('--list PATH') { |v| list = v }
end.parse!
abort 'rebalance_worlds: give logs with run_worlds.rb timing tables' if ARGV.empty?

median = lambda do |values|
  s = values.sort
  s.size.odd? ? s[s.size / 2] : (s[s.size / 2 - 1] + s[s.size / 2]) / 2.0
end

# log => { world => seconds } (passing worlds only: a failed world's time says little)
times = {}
ARGV.each do |path|
  rows = {}
  table = false
  File.foreach(path, encoding: 'UTF-8', invalid: :replace) do |line|
    text = line.scrub.chomp.sub(/\A\d{4}-\d\d-\d\dT\S+Z /, '') # Actions log timestamps
    if text.start_with?('== world timings')
      table = true
    elsif table
      secs, world, status = text.strip.split(/\s+/)
      if status.nil? || secs !~ /\A[\d.]+\z/
        table = false
        next
      end
      rows[world] = secs.to_f if status == 'PASS'
    end
  end
  times[path] = rows unless rows.empty?
end
abort 'rebalance_worlds: no timing tables found' if times.empty?

speed = times.keys.to_h { |log| [log, 1.0] }
weight = {}
20.times do
  samples = Hash.new { |h, k| h[k] = [] }
  times.each { |log, rows| rows.each { |world, secs| samples[world] << secs / speed[log] } }
  weight = samples.transform_values(&median)
  times.each { |log, rows| speed[log] = median.(rows.map { |world, secs| secs / weight[world] }) }
  norm = median.(speed.values)
  speed.transform_values! { |v| v / norm }
end

lines = File.readlines(list, chomp: true)
entries = lines.each_with_index.filter_map do |line, i|
  body = line.sub(/#.*/, '').strip
  next if body.empty?

  world, old, mode = body.split
  [i, world, old.to_i, mode]
end
cost_old = entries.to_h { |_, world, old, _| [world, old.to_f] }
cost_new = entries.to_h { |_, world, old, _| [world, weight.key?(world) ? [weight[world].round, 1].max.to_f : old.to_f] }
untimed = entries.map { |e| e[1] }.reject { |w| weight.key?(w) }

# the queue of run_worlds.rb --jobs: heaviest (by WEIGHTS) first, each to the first free slot; its time by COST
queue_span = lambda do |weights, cost|
  free = [0.0] * jobs
  entries.each_with_index.sort_by { |(_, w, _, _), i| [-weights[w], i] }.each do |(_, w, _, _), _|
    free[free.index(free.min)] += cost[w]
  end
  free.max
end
shard_span = lambda do |weights, cost|
  loads = [0.0] * jobs
  real = [0.0] * jobs
  entries.each_with_index.sort_by { |(_, w, _, _), i| [-weights[w], i] }.each do |(_, w, _, _), _|
    k = loads.each_with_index.min_by { |load, idx| [load, idx] }.last
    loads[k] += weights[w]
    real[k] += cost[w]
  end
  real.max
end

puts "#{times.size} logs, #{entries.size} worlds, #{untimed.size} without timings (weight kept)"
untimed.each { |w| puts "  untimed: #{w}" }
puts format('measured work %.0f s, %.0f s over %d slots', cost_new.values.sum, cost_new.values.sum / jobs, jobs)
puts format('old weights: queue ~%.0f s, --shard ~%.0f s', queue_span.(cost_old, cost_new), shard_span.(cost_old, cost_new))
puts format('new weights: queue ~%.0f s, --shard ~%.0f s', queue_span.(cost_new, cost_new), shard_span.(cost_new, cost_new))
return if dry_run

entries.each do |i, world, _, mode|
  lines[i] = [format('%-26s %4d', world, cost_new[world]), mode].compact.join(' ')
end
File.write(list, "#{lines.join("\n")}\n")
puts "rewrote #{list}"
