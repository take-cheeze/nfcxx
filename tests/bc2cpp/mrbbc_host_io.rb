#!/usr/bin/env ruby
# frozen_string_literal: true

# Pipes, IO.popen, child redirections, ENV writes, fork, syscall and JSON of the hosted mrbbc runtime against CRuby's: each
# program of tests/mrbbc/host_io, built for the 8- and 4-byte value layouts on libuv and once on the POSIX host layer with a
# collection before every allocation, must print what CRuby prints and leave the same files.
#
#   bundle exec ruby tests/bc2cpp/mrbbc_host_io.rb [NAME...]   (thread_ractor_NAME: a program of tests/mrbbc/thread_ractor)
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
programs = Dir[File.join(root, 'tests/mrbbc/host_io/*.rb')].sort
programs.select! { |path| ARGV.include?(File.basename(path, '.rb')) } unless ARGV.empty?
abort 'no such program' if programs.empty? && ARGV.none? { |a| a.start_with?('thread_ractor_') }
# (their reference is CRuby's own Ractor::Port, which the closed program's prelude follows)
unless defined?(Ractor::Port)
  programs.reject! { |path| File.basename(path) == 'ractor_ports.rb' }
  warn 'host I/O: ractor_ports skipped, its reference needs CRuby 3.5 or later' unless ENV['HOST_IO_BUILD']
end

run = lambda do |command, dir, env = {}|
  Dir.mkdir(dir)
  out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', **env }, *command, chdir: dir)
  [out, err, status.exitstatus]
end

# MRBBC_HOST_BACKEND picks the host layer of a build, so the POSIX one is a process of its own
if ENV['HOST_IO_BUILD']
  source, output, value = ENV['HOST_IO_BUILD'].split("\n")
  # (a program may name a source compiled in front of it: "# with: PATH" on its first line)
  with = File.open(source, &:gets)[/\A# with: (\S+)/, 1]
  root = File.expand_path('../..', __dir__)
  ScriptWorldMrbbcBuild.build(sources: [*(File.join(root, with) if with), source], output: output, value: value)
  exit
end

ScriptWorldMrbbcBuild.ensure_lower
checks = 0
Dir.mktmpdir('mrbbc-host-io') do |dir|
  jobs = programs.product([%w[8 libuv], %w[4 libuv], %w[8 posix]])
  built = jobs.each_slice(3).flat_map do |slice|
    slice.map do |path, (value, backend)|
      name = "#{File.basename(path, '.rb')}-#{value}-#{backend}"
      Thread.new do
        exe = File.join(dir, name)
        log, status = Open3.capture2e({ 'HOST_IO_BUILD' => [path, exe, value].join("\n"), 'MRBBC_HOST_BACKEND' => backend },
                                      RbConfig.ruby, __FILE__)
        raise "#{name}: #{log}" unless status.success?
        [path, name, exe, backend]
      end
    end.map(&:value)
  end
  built.each do |path, name, exe, backend|
    want = run.call([RbConfig.ruby, '-W0', path], File.join(dir, "#{name}-ruby"))
    raise "reference #{name}: #{want}" unless want[2].zero?
    got = run.call([exe], File.join(dir, "#{name}-run"), backend == 'posix' ? { 'MRBBC_GC_THRESHOLD' => '1' } : {})
    if got != want
      File.write(File.join(dir, 'want'), want.join("\n"))
      File.write(File.join(dir, 'got'), got.join("\n"))
      raise "#{name}:\n#{Open3.capture2('diff', File.join(dir, 'want'), File.join(dir, 'got')).first}"
    end
    checks += 1
  end
end
# what the build refuses of a Ractor (bc2cpp/tools/script_world/ractor_check.rb): a program and the words of the refusal
REFUSED = {
  "x = 1\nRactor.new { x }\n" => 'outer local variable x',
  "x = 1\nRactor.new { [1].each { x = 2 } }\n" => 'outer local variable x',
  "Ractor.new { $g }\n" => 'global variable $g',
  "Ractor.new { LIMIT = 1 }\n" => 'set a constant',
  "Ractor.new { @n }\n" => 'cannot use @n',
  "Ractor.new(&proc { })\n" => 'block written at the call',
  "R = Ractor\nRactor.new { }\n" => 'only used as Ractor.name'
}.freeze
Dir.mktmpdir('mrbbc-ractor') do |dir|
  # loading the check does not load prism: a build requires it before bundler/setup picks the Gemfile's prism
  loaded, _, status = Open3.capture3(RbConfig.ruby, '-e', 'require ARGV[0]; print defined?(Prism).inspect',
                                     File.join(root, 'bc2cpp/tools/script_world/ractor_check.rb'))
  raise "ractor_check loads prism (#{loaded})" unless status.success? && loaded == 'nil'
  checks += 1
  REFUSED.each_with_index do |(source, words), i|
    path = File.join(dir, "#{i}.rb")
    File.write(path, source)
    _, err, status = Open3.capture3(RbConfig.ruby, '-e', 'require ARGV[0]; RactorCheck.uses?([ARGV[1]])',
                                    File.join(root, 'bc2cpp/tools/script_world/ractor_check.rb'), path)
    raise "not refused: #{source.inspect} (#{err})" if status.success? || !err.include?(words)
    checks += 1
  end
end
# ThreadRactor's block (thread_ractor_check.rb): what the build refuses, and what it takes
THREAD_REFUSED = {
  "n = 0\nThreadRactor.new { n = 1 }\n" => 'assigns the outer local variable n',
  "n = 0\nThreadRactor.new { [1].each { n += 1 } }\n" => 'assigns the outer local variable n',
  "ThreadRactor.new { $g = 1 }\n" => 'cannot set the global variable $g',
  "i = 0\nwhile i < 3\n  from = i\n  ThreadRactor.new { from + 1 }\n  i += 1\nend\n" => 'which the loop around it assigns',
  "for k in [1, 2]\n  ThreadRactor.new { k }\nend\n" => 'which the loop around it assigns'
}.freeze
THREAD_TAKEN = [
  "base = [1]\n3.times { |k| from = k; ThreadRactor.new { base.map { |x| x + from } } }\n",
  "i = 0\nwhile i < 3\n  [i].each { |k| ThreadRactor.new { k } }\n  i += 1\nend\n",
  "x = 1\nThreadRactor.new { y = x; y += 1; y }\n"
].freeze
Dir.mktmpdir('mrbbc-thread-ractor') do |dir|
  check = File.join(root, 'bc2cpp/tools/script_world/thread_ractor_check.rb')
  run_check = lambda do |source, i|
    path = File.join(dir, "#{i}.rb")
    File.write(path, source)
    Open3.capture3(RbConfig.ruby, '-e', 'require ARGV[0]; ThreadRactorCheck.check!([ARGV[1]])', check, path)
  end
  THREAD_REFUSED.each_with_index do |(source, words), i|
    _, err, status = run_check.call(source, i)
    raise "not refused: #{source.inspect} (#{err})" if status.success? || !err.include?(words)
    checks += 1
  end
  THREAD_TAKEN.each_with_index do |source, i|
    _, err, status = run_check.call(source, "ok#{i}")
    raise "refused: #{source.inspect} (#{err})" unless status.success?
    checks += 1
  end
end
# the runtime with worker threads and files (Linux, 8-byte values: docs/notes/mrbbc-thread-ractor.md): each program of
# tests/mrbbc/thread_ractor prints what its .want has
threaded = Dir[File.join(root, 'tests/mrbbc/thread_ractor/*.rb')].sort
threaded.select! { |path| ARGV.include?("thread_ractor_#{File.basename(path, '.rb')}") } unless ARGV.empty?
threaded = [] unless RbConfig::CONFIG['host_os'].start_with?('linux')
Dir.mktmpdir('mrbbc-thread-ractor-run') do |dir|
  threaded.each do |path|
    exe = File.join(dir, File.basename(path, '.rb'))
    ScriptWorldMrbbcBuild.build(sources: [path], output: exe, value: '8', rt_cflags: '-DMRBBC_THREADS=1 -pthread', threads: true)
    got = run.call([exe], "#{exe}-run", { 'TMPDIR' => dir })
    want = [File.read(path.sub(/\.rb\z/, '.want')), '', 0]
    raise "thread_ractor_#{File.basename(path, '.rb')}: got #{got.inspect}, not #{want.inspect}" if got != want
    checks += 1
  end
end
puts "host I/O: #{checks} checks passed (#{programs.size} programs)"
