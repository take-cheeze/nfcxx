#!/usr/bin/env ruby
# frozen_string_literal: true

# Reorders the parallel group of bc2cpp/scripts/bc2cpp/checks.list so the checks job's shards carry equal work.
# timed_checks.rb (in the world) deals the group's lines round-robin, line i to shard i % COUNT, so the order is the
# balance. Input: checks-job logs (each ends with timed_checks.rb's "== check timings" table), e.g.
#
#   gh api repos/OWNER/nfcxx/actions/jobs/JOB/logs > logs/JOB.log   # a few runs' checks (0), (1), (2)
#   ruby scripts/ci/rebalance_checks.rb [--shards 3] [--dry-run] logs/*.log
#
# Runners differ in speed by up to ~1.6x, so a raw time says little; t(check, job) is fitted as weight(check) *
# speed(job) by alternating medians. Lines are then sorted heaviest first and dealt in rounds of COUNT, each round's
# heaviest line to the shard with the least load so far: every shard keeps the same line count (round-robin needs
# that) and starts its heaviest checks first. Checks with no timing get the median weight.
require 'optparse'

shards = 3
dry_run = false
list = File.expand_path('../../bc2cpp/scripts/bc2cpp/checks.list', __dir__)
OptionParser.new do |o|
  o.on('--shards N', Integer) { |v| shards = v }
  o.on('--dry-run', 'print the balance, leave the list') { dry_run = true }
  o.on('--list PATH') { |v| list = v }
end.parse!
abort 'rebalance_checks: give checks-job logs' if ARGV.empty?

median = lambda do |values|
  s = values.sort
  s.size.odd? ? s[s.size / 2] : (s[s.size / 2 - 1] + s[s.size / 2]) / 2.0
end

# job => { command => seconds }
times = {}
ARGV.each do |path|
  rows = {}
  table = false
  File.foreach(path, encoding: 'UTF-8', invalid: :replace) do |line|
    text = line.scrub.chomp.sub(/\A\d{4}-\d\d-\d\dT\S+Z /, '') # Actions log timestamps
    if text.include?('== check timings')
      table = true
    elsif table
      break if text =~ /\A\s*[\d.]+\s+total\z/

      secs, rest = text.strip.split(/\s+/, 2)
      rows[rest] = secs.to_f if rest && !rest.start_with?('FAILED')
    end
  end
  times[path] = rows unless rows.empty?
end
abort 'rebalance_checks: no timing tables found' if times.empty?

speed = times.keys.to_h { |job| [job, 1.0] }
weight = {}
20.times do
  samples = Hash.new { |h, k| h[k] = [] }
  times.each { |job, rows| rows.each { |command, secs| samples[command] << secs / speed[job] } }
  weight = samples.transform_values(&median)
  times.each { |job, rows| speed[job] = median.(rows.map { |command, secs| secs / weight[command] }) }
  norm = median.(speed.values)
  speed.transform_values! { |v| v / norm }
end

lines = File.readlines(list, chomp: true)
first = lines.index { |l| l =~ /\A#\s*ci:parallel\s+begin\b/ } or abort 'rebalance_checks: no parallel group'
last = lines.index { |l| l =~ /\A#\s*ci:parallel\s+end\b/ } or abort 'rebalance_checks: no group end'
body = lines[(first + 1)...last]
abort 'rebalance_checks: the group holds more than one command per line' if body.any? { |l| l.end_with?('\\') }
commands = body.reject { |l| l.strip.empty? || l.lstrip.start_with?('#') }
abort 'rebalance_checks: only command lines may sit in the group' unless commands.size == body.size

fallback = median.(weight.values)
untimed = commands.reject { |c| weight[c] }
cost = commands.to_h { |c| [c, weight.fetch(c, fallback)] }

# A shard runs its lines 4 at a time in order (checks.list's "ci:parallel begin 4").
slots = lines[first][/\d+/]&.to_i || 3
span = lambda do |costs|
  free = [0.0] * slots
  costs.each { |t| free[free.index(free.min)] += t }
  free.max
end
report = lambda do |label, order|
  parts = (0...shards).map do |s|
    costs = order.each_with_index.select { |_, i| i % shards == s }.map { |c, _| cost[c] }
    format('%<n>d lines, %<sum>.0fs work, ~%<span>.0fs', n: costs.size, sum: costs.sum, span: span.(costs))
  end
  puts "#{label}: #{parts.join(' | ')}"
end

bins = Array.new(shards) { [] }
commands.sort_by { |c| [-cost[c], c] }.each_slice(shards) do |round|
  order = (0...shards).sort_by { |b| [bins[b].sum { |c| cost[c] }, b] }
  round.each_with_index { |c, i| bins[order[i]] << c }
end
balanced = Array.new(bins.map(&:size).max) { |i| bins.filter_map { |bin| bin[i] } }.flatten

puts "#{times.size} job logs, #{commands.size} checks, #{untimed.size} without timings (median weight)"
untimed.each { |c| puts "  untimed: #{c}" }
report.('current ', commands)
report.('balanced', balanced)
return if dry_run

File.write(list, (lines[0..first] + balanced + lines[last..]).join("\n") + "\n")
puts "rewrote #{list}"
