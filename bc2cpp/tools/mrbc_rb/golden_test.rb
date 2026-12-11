# frozen_string_literal: true

# Compares MrbcRb.compile with the fork's `mrbc -g`, byte for byte, on the snippets below.
#   MRBC=<path to the fork's mrbc> bundle exec ruby bc2cpp/tools/mrbc_rb/golden_test.rb
# Without MRBC (or when it does not run) the emitter is checked against the snapshot of the oracle's output instead
# (snapshot.txt and snapshot_world.txt, see snapshot.rb: every snippet, group, bc2cpp/ file and, with a world checkout, every gem set), so
# no mrbc is needed; an input not in the snapshot fails.

require 'etc'
require 'fileutils'
require 'tmpdir'
require 'open3'
require_relative 'mrbc_rb'
require_relative 'golden_data'
require_relative 'snapshot'

oracle = ENV.fetch('MRBC', nil)
unless oracle && File.executable?(oracle)
  puts 'no MRBC: comparing with the snapshot of the oracle (snapshot.txt, snapshot_world.txt)'
  exit MrbcRb::Snapshot.verify
end

# The oracle's runs (one mrbc process each, about 8000 in all) are what this test waits on: ORACLE_JOBS of them run at once in
# threads, a window ahead of the checks, which stay one at a time in the order they print (the emitter runs only on this
# thread). FETCH runs the oracle for an item and returns what the check needs; the block gets each item with its result.
ORACLE_JOBS = Integer(ENV.fetch('MRBC_RB_ORACLE_JOBS', ''), exception: false) || Etc.nprocessors

def each_with_oracle(items, fetch)
  results = {}
  lock = Mutex.new
  ready = ConditionVariable.new
  window = SizedQueue.new(ORACLE_JOBS * 4)
  queue = Queue.new
  items.each_with_index { |item, i| queue << [item, i] }
  queue.close
  workers = Array.new([ORACLE_JOBS, items.size].min) do
    Thread.new do
      loop do
        # a place in the window before an item: the items are taken in order, so the next one to check always has one
        window << true
        job = queue.pop
        break window.pop unless job

        result = begin
          [:ok, fetch.call(job[0])]
        rescue Exception => e # rubocop:disable Lint/RescueException -- re-raised on the checking thread
          [:error, e]
        end
        lock.synchronize do
          results[job[1]] = result
          ready.broadcast
        end
      end
    end
  end
  items.each_with_index do |item, i|
    kind, value = lock.synchronize do
      ready.wait(lock) until results.key?(i)
      results.delete(i)
    end
    window.pop
    raise value if kind == :error

    yield item, value
  end
ensure
  queue&.close
  workers&.each(&:kill)
end

# the oracle on SOURCE as t.rb (`mrbc -g [FLAGS] -o t.mrb t.rb` in a directory of its own): [status, stderr, image or nil]
snippet_oracle = lambda do |flags|
  lambda do |src|
    Dir.mktmpdir('mrbc_rb') do |dir|
      rb = File.join(dir, 't.rb')
      mrb = File.join(dir, 't.mrb')
      File.binwrite(rb, src + "\n")
      _out, err, status = Open3.capture3(oracle, '-g', *flags, '-o', mrb, 't.rb', chdir: dir)
      [status, err, status.success? ? File.binread(mrb) : nil]
    end
  end
end

failures = 0
each_with_oracle(SNIPPETS, snippet_oracle.call([])) do |src, (status, err, expected)|
  unless status.success?
    puts "SKIP: the oracle failed on #{src.inspect}: #{err.strip}"
    next
  end
  begin
    actual = MrbcRb.compile(src + "\n", 't.rb')
  rescue MrbcRb::Unsupported => e
    puts "UNSUPPORTED #{src.inspect}: #{e.message}"
    failures += 1
    next
  end
  if actual == expected
    puts "ok   #{src.inspect}"
  else
    failures += 1
    puts "FAIL #{src.inspect}: #{actual.bytesize} bytes, expected #{expected.bytesize}"
    puts "  got      #{actual.unpack1('H*')}"
    puts "  expected #{expected.unpack1('H*')}"
  end
end

puts failures.zero? ? "all #{SNIPPETS.size} snippets match" : "#{failures} snippet(s) differ"

# `--no-optimize`: every 3rd snippet again, against `mrbc -g --no-optimize` (the emitter with no_optimize: no peephole, every
# operator a plain send). A snippet the emitter leaves Unsupported there is counted, not failed; a wrong binary is.
noopt_same = noopt_unsupported = noopt_skipped = 0
noopt_snippets = SNIPPETS.each_with_index.select { |_, i| (i % 3).zero? }.map(&:first)
each_with_oracle(noopt_snippets, snippet_oracle.call(['--no-optimize'])) do |src, (status, _err, expected)|
  unless status.success?
    noopt_skipped += 1
    next
  end
  begin
    actual = MrbcRb.with_options(no_optimize: true) { MrbcRb.compile(src + "\n", 't.rb') }
  rescue MrbcRb::Unsupported, MrbcRb::Error
    noopt_unsupported += 1
    next
  end
  if actual == expected
    noopt_same += 1
  else
    failures += 1
    puts "FAIL --no-optimize #{src.inspect}"
  end
end
puts "--no-optimize: #{noopt_same} snippets identical, #{noopt_unsupported} unsupported, #{noopt_skipped} rejected by the oracle"

# Multi-file programs (MrbcRb.compile_files): the files of one command line `mrbc -g a.rb b.rb c.rb`, compiled as one program.
# Each group below must match the oracle (a group the emitter leaves Unsupported is a failure here: they are all covered).

multi_failures = 0
# the group's files in a directory of their own, kept until the group is checked (their names are in the image)
group_oracle = lambda do |(group, gi)|
  dir = Dir.mktmpdir('mrbc_rb_multi')
  paths = group.each_with_index.map do |src, i|
    File.join(dir, "g#{gi}_#{i}.rb").tap { |path| File.binwrite(path, src) }
  end
  mrb = File.join(dir, 'o.mrb')
  _o, err, status = Open3.capture3(oracle, '-g', '-o', mrb, *paths)
  [dir, paths, status, err, status.success? ? File.binread(mrb) : nil]
end
each_with_oracle(MULTI_FILE_GROUPS.each_with_index.to_a, group_oracle) do |(group, gi), (dir, paths, status, err, expected)|
  unless status.success?
    puts "SKIP: the oracle failed on group #{gi}: #{err.strip}"
    next
  end
  begin
    got = MrbcRb.compile_files(group.zip(paths))
  rescue MrbcRb::Unsupported => e
    puts "UNSUPPORTED multi-file group #{gi} #{group.inspect}: #{e.message}"
    multi_failures += 1
    next
  end
  next if got == expected

  puts "FAIL multi-file group #{gi} #{group.inspect}"
  multi_failures += 1
ensure
  FileUtils.rm_rf(dir) if dir
end

# Files named twice on one command line (`mrbc -g a.rb b.rb a.rb`): the second a.rb reuses the first one's index in the filename table,
# and a node built at line 0 of the next file takes that file's index minus one (init_var_header). [sources, order of the files].
MULTI_FILE_REPEATS = [
  [["a = 1\nputs a\n"], [0, 0]],
  [["a = 1\n", "b = 2\n"], [0, 1, 0]],
  [["a = 1\n", "b = 2\n"], [0, 1, 1]],
  [["a = 1\n", "b = 2\n", "c = 3\n"], [0, 1, 2, 1, 0]],
  [["a = 1\n", "b = 2\n"], [1, 0, 1, 0]],
  [["def m; end\n", "m\n"], [0, 1, 0, 1]],
  [["a = 1\na += 1\n", "b = 2\nputs b\n", "c = 3\n\na += 1\n"], [1, 0, 1]],
  [["a = 1\nputs a\n", "b = 2\nputs b\n"], [0, 1, 0]],
  [["a = 1\n# c\n", "b = 2\n"], [0, 1, 0]]
].freeze
MULTI_FILE_REPEATS.each_with_index do |(sources, order), ri|
  Dir.mktmpdir('mrbc_rb_repeat') do |dir|
    paths = sources.each_with_index.map { |src, i| File.join(dir, "r#{ri}_#{i}.rb").tap { |path| File.binwrite(path, src) } }
    mrb = File.join(dir, 'o.mrb')
    _o, err, status = Open3.capture3(oracle, '-g', '-o', mrb, *order.map { |i| paths[i] })
    unless status.success?
      puts "SKIP: the oracle failed on repeat #{ri}: #{err.strip}"
      next
    end
    begin
      got = MrbcRb.compile_files(order.map { |i| [sources[i], paths[i]] })
    rescue MrbcRb::Unsupported => e
      puts "UNSUPPORTED repeated-file group #{ri}: #{e.message}"
      multi_failures += 1
      next
    end
    next if got == File.binread(mrb)

    puts "FAIL repeated-file group #{ri} #{sources.inspect} #{order.inspect}"
    multi_failures += 1
  end
end
puts multi_failures.zero? ? "all #{MULTI_FILE_GROUPS.size} multi-file groups match" : "#{multi_failures} multi-file group(s) differ"
failures += multi_failures

# Real multi-file inputs: the mrblib files of the gems next to the oracle (the order the build compiles them: sorted), each set
# whole and then each pair of neighbours. Unsupported is counted, not failed; a wrong binary is.
mruby_dir = File.expand_path('../..', oracle)
world_root = File.expand_path('../..', mruby_dir)
sets = { 'core mrblib' => Dir["#{mruby_dir}/mrblib/*.rb"].sort.reject { |p| p.end_with?('/10error.rb') } }
(Dir["#{mruby_dir}/mrbgems/*"] + Dir["#{world_root}/3rd/*"] + Dir["#{world_root}/mruby-*"]).sort.each do |gem_dir|
  sets[File.basename(gem_dir)] = Dir["#{gem_dir}/mrblib/**/*.rb"].sort
end
sets.reject! { |_, files| files.size < 2 }
multi_total = multi_same = multi_unsupported = 0
# the image `mrbc -g -o OUT PATHS...` writes, or nil when it fails
files_oracle = lambda do |paths|
  Dir.mktmpdir('mrbc_rb_multi') do |dir|
    mrb = File.join(dir, 'o.mrb')
    _o, _e, status = Open3.capture3(oracle, '-g', '-o', mrb, *paths)
    status.success? ? File.binread(mrb) : nil
  end
end
file_sets = sets.flat_map { |name, files| ([files] + files.each_cons(2).to_a).map { |paths| [name, paths] } }
each_with_oracle(file_sets, ->((_, paths)) { files_oracle.call(paths) }) do |(name, paths), expected|
  multi_total += 1
  unless expected
    multi_total -= 1
    next
  end
  begin
    got = MrbcRb.compile_files(paths.map { |path| [File.binread(path), path] })
  rescue MrbcRb::Unsupported, MrbcRb::Error
    multi_unsupported += 1
    next
  end
  if got == expected
    multi_same += 1
  else
    puts "  DIFF #{name}: #{paths.map { |p| File.basename(p) }.join(' ')}"
    failures += 1
  end
end
puts "multi-file corpus: #{multi_same} of #{multi_total} file sets identical (#{sets.size} gems, #{multi_unsupported} unsupported)"

# The corpus: every Ruby file under bc2cpp/ that the emitter covers must match the oracle. A file it does not cover is
# counted, not failed (Unsupported is the honest answer; a wrong binary is not).
corpus = Dir.glob('bc2cpp/**/*.rb').sort
covered = 0
corpus_failures = []
# (the oracle also runs on the few files the emitter does not cover: its image is then not looked at)
each_with_oracle(corpus, ->(path) { files_oracle.call([path]) }) do |path, expected|
  src = File.binread(path)
  begin
    got = MrbcRb.compile(src, path)
  rescue MrbcRb::Unsupported, MrbcRb::Error
    next
  end
  covered += 1
  corpus_failures << path unless expected && expected == got
end
puts "corpus: #{covered} of #{corpus.size} files covered, #{corpus_failures.size} differ from the oracle"
corpus_failures.each { |path| puts "  DIFF #{path}" }
failures += corpus_failures.size
puts failures.zero? ? 'all checks pass' : "#{failures} problem(s)"
exit(failures.zero? ? 0 : 1)
