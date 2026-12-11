#!/usr/bin/env ruby
# frozen_string_literal: true

# Runs bc2cpp worlds (tests/bc2cpp/run_<world>.sh) one after another in one process tree, so a CI job pays for the checkout, Ruby
# and the build tools once for several worlds instead of once per world (.github/workflows/ci.yml shards the list).
#
#   ruby tests/bc2cpp/run_worlds.rb [--backend cpp|mrbbc] [--shard N/M] [--jobs N] [--list FILE] [--print] [WORLD...]
#     --backend   mrbbc (default) uses worlds-mrbbc.list and rejects skipped worlds; cpp uses worlds.list
#     --shard N/M  run shard N of M (0-based): the worlds of tests/bc2cpp/worlds.list balanced by their weights (the heaviest
#                  first, each to the lightest shard so far), so a world's shard depends only on the list
#     --jobs N     (mrbbc) run the selected worlds N at a time (0: one per processor) from one queue, the heaviest by weight
#                  first, each world's output printed in one piece when it ends: a world starts as soon as any other ends,
#                  so no shard waits on a mis-estimated weight (the mrbbc-worlds CI job)
#     --list FILE  the worlds list (default tests/bc2cpp/worlds-mrbbc.list: `<world> <weight> [<mrbc_rb mode>]` per line)
#     --print      print the selected worlds, one per line, and run nothing
#     WORLD...     run these worlds (in the order given) instead of a shard
#   Environment: BC2CPP_MRBC_RB_OVERRIDE replaces every world's mrbc_rb mode (a workflow dispatch's input; `record` means verify
#   plus recording); BC2CPP_MRBC_RECORD_DIR is the directory the per-world snapshot records go to when the override is `record`.
#
# Every world runs even after one fails; the exit status is 1 when any failed. A world's `SKIP` line (a missing tool) is a pass
# here as it is for run_<world>.sh. The build directories the script-world kind leaves in the world's mruby build are removed
# before each world: two worlds in one checkout share them, and a stale one from the previous world fails the next one.
require 'etc'
require 'optparse'
require 'fileutils'
require 'open3'

ROOT = File.expand_path('../..', __dir__)
WORLD_BUILD = File.join(ROOT, 'build/bc2cpp/rpg-maker-clone/3rd/mruby/build')
STALE_DIRS = %w[scriptcompiled scriptinterpreted].freeze

options = { backend: 'mrbbc' }
OptionParser.new do |o|
  o.on('--backend NAME', %w[cpp mrbbc]) { |v| options[:backend] = v }
  o.on('--shard N/M') { |v| options[:shard] = v }
  o.on('--list FILE') { |v| options[:list] = v }
  o.on('--print') { options[:print] = true }
  o.on('--jobs N', Integer) { |v| options[:jobs] = v.positive? ? v : Etc.nprocessors }
end.parse!
abort '--jobs: the cpp worlds share one mruby build; run them one at a time' if options[:jobs] && options[:backend] == 'cpp'
options[:list] ||= File.join(ROOT, options[:backend] == 'mrbbc' ? 'tests/bc2cpp/worlds-mrbbc.list' : 'tests/bc2cpp/worlds.list')

# World => [weight, mode].
def read_list(path)
  File.readlines(path, chomp: true).filter_map do |line|
    line = line.sub(/#.*/, '').strip
    next if line.empty?

    world, weight, mode = line.split
    abort "#{path}: bad line #{line.inspect} (want: world weight [mode])" unless world && weight =~ /\A\d+\z/
    [world, [weight.to_i, mode]]
  end.to_h
end

def shard_of(list, n, m)
  abort "bad shard #{n}/#{m}" unless m.positive? && (0...m).cover?(n)

  loads = Array.new(m, 0)
  assigned = Array.new(m) { [] }
  list.each_with_index.sort_by { |(_, (weight, _)), i| [-weight, i] }.each do |(world, (weight, _)), _i|
    k = loads.each_with_index.min_by { |load, idx| [load, idx] }.last
    loads[k] += weight
    assigned[k] << world
  end
  # Back in list order, so the log reads like the list.
  assigned[n].sort_by { |w| list.keys.index(w) }
end

list = read_list(options[:list])
worlds =
  if ARGV.any?
    ARGV.each { |w| abort "#{w}: not in #{options[:list]}" unless list.key?(w) }
    ARGV.dup
  elsif options[:shard]
    n, m = options[:shard].split('/', 2).map { |x| Integer(x) }
    shard_of(list, n, m)
  else
    list.keys
  end

if options[:print]
  puts worlds
  exit 0
end

override = ENV['BC2CPP_MRBC_RB_OVERRIDE'].to_s
record_dir = ENV['BC2CPP_MRBC_RECORD_DIR'].to_s
started_all = Process.clock_gettime(Process::CLOCK_MONOTONIC)
# Runs one world; its output goes to OUT (this process's stdout, or a buffer under --jobs). [status, seconds].
run_world = lambda do |world, out|
  script = File.join(ROOT, "tests/bc2cpp/run_#{world}.sh")
  unless File.exist?(script)
    out << "::error::#{world}: #{script} does not exist\n"
    next [:missing, 0.0]
  end

  STALE_DIRS.each { |d| FileUtils.rm_rf(File.join(WORLD_BUILD, d)) } if options[:backend] == 'cpp'
  mode = override.empty? ? (list[world][1] || 'verify') : override
  env = { 'SCRIPT_WORLD_BACKEND' => options[:backend] }
  if options[:backend] == 'mrbbc'
    # This route uses the Ruby bytecode emitter without a native mrbc oracle.
    mode = nil
    env['BC2CPP_MRBC_RB'] = nil
    env['BC2CPP_MRBC_SNAPSHOT_RECORD'] = nil
  end
  env['BC2CPP_MRBC_RB'] = mode == 'record' ? 'verify' : mode if mode
  env['BC2CPP_MRBC_SNAPSHOT_RECORD'] = File.join(record_dir, "mrbc-record-#{world}.txt") if mode == 'record' && !record_dir.empty?

  out << "::group::bc2cpp world #{world} (#{options[:backend]})#{" (mrbc_rb #{mode})" if mode}\n"
  out.flush if out.respond_to?(:flush)
  started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  ok = false
  if options[:backend] == 'mrbbc'
    skipped = false
    Open3.popen2e(env, script, chdir: ROOT) do |input, output, wait|
      input.close
      output.each_line do |line|
        skipped ||= line.start_with?('SKIP')
        out << line
      end
      ok = wait.value.success? && !skipped
    end
  else
    ok = system(env, script, chdir: ROOT)
  end
  seconds = Process.clock_gettime(Process::CLOCK_MONOTONIC) - started
  out << "::endgroup::\n"
  out << "::error::bc2cpp world #{world} failed (see its group above)\n" unless ok
  [ok ? :pass : :fail, seconds]
end

results = []
if options[:jobs]
  # A queue, heaviest first by the list's weights (then list order), OPTIONS[:jobs] worlds at a time; a world's output is
  # printed in one piece when it ends.
  order = worlds.each_with_index.sort_by { |w, i| [-list[w][0], i] }.map(&:first)
  queue = Queue.new
  order.each { |w| queue << w }
  queue.close
  lock = Mutex.new
  Array.new([options[:jobs], worlds.size].min) do
    Thread.new do
      while (world = queue.pop)
        buffer = +''
        status, seconds = run_world.call(world, buffer)
        lock.synchronize do
          print buffer
          puts format('bc2cpp world %s: %s in %.1f s (at %.1f s)', world, status.to_s.upcase, seconds,
                      Process.clock_gettime(Process::CLOCK_MONOTONIC) - started_all)
          $stdout.flush
          results << [world, status, seconds]
        end
      end
    end
  end.each(&:join)
else
  worlds.each do |world|
    status, seconds = run_world.call(world, $stdout)
    results << [world, status, seconds]
    $stdout.flush
  end
end
wall = Process.clock_gettime(Process::CLOCK_MONOTONIC) - started_all

# The timings, heaviest first: `== world timings` then `<seconds> <world> <status>` lines (scripts/ci/rebalance_worlds.rb reads
# them from job logs). Under tests/bc2cpp/run_parallel.sh, which shows a passing command's output only through its summary
# file, the table goes there too.
failed = results.reject { |_, status, _| status == :pass }
table = ["== world timings (#{options[:backend]}#{", shard #{options[:shard]}" if options[:shard]}" \
         "#{", #{options[:jobs]} at a time" if options[:jobs]})",
         *results.sort_by { |world, _, seconds| [-seconds, world] }
                 .map { |world, status, seconds| format('%7.1f %-26s %s', seconds, world, status.to_s.upcase) },
         format('%7.1f total, %.1f wall, %d/%d passed', results.sum { |r| r[2] }, wall, results.size - failed.size,
                results.size)]
puts '', table
File.write(ENV['RUN_PARALLEL_SUMMARY'], "#{table.join("\n")}\n") unless ENV['RUN_PARALLEL_SUMMARY'].to_s.empty?
exit(failed.empty? ? 0 : 1)
