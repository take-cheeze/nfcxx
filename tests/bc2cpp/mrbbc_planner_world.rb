# frozen_string_literal: true
# The native worlds of the driver's planner helpers (scripts/nfcxx-mrbbc.rb, the HELPER_LIST entries with a script:): the
# helper is built from its registry entry, as scripts/setup-mrbbc-scripts.rb builds it, into a temporary directory, and every
# case runs both ways, the Ruby script (the reference) and the executable, in the same state: the case's setup (shell, run in
# its directory before each side), working directory, environment, arguments and standard input. stdout bytes, stderr bytes
# and the exit status must be the same, and so must the output of the case's after (shell, run after each side: the side
# effects).
#
#   ruby tests/bc2cpp/mrbbc_planner_world.rb HELPER CASES [BENCH_CASE_INDEX]
#     CASES: one JSON object per line: "args" (base64 strings), and optionally "stdin" (base64), "env" (NAME => value),
#     "chdir" (a directory), "setup" and "after" (shell). Each side runs with a fresh environment: PATH and HOME of this
#     process unless the case sets them, then the case's variables.
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'
require_relative '../../scripts/nfcxx-mrbbc'

root = File.expand_path('../..', __dir__)
name, cases_file, bench = ARGV
abort 'usage: mrbbc_planner_world.rb HELPER CASES [BENCH_CASE_INDEX]' unless name && cases_file
helper = NfcxxMrbbc::HELPERS.fetch(name)
abort "#{name}: no script: in its HELPER_LIST entry" unless helper.script
reference = File.join(root, 'scripts', helper.script)
cases = File.readlines(cases_file, chomp: true).reject { |line| line.strip.empty? }.map { |line| JSON.parse(line) }
abort 'the world has no cases' if cases.empty?

def run_side(command, kase, root)
  dir = kase['chdir'] || root
  env = { 'PATH' => ENV.fetch('PATH', '/usr/bin:/bin'), 'HOME' => ENV.fetch('HOME', '/') }.merge(kase.fetch('env', {}))
  if kase['setup']
    _, err, st = Open3.capture3(env, '/bin/sh', '-c', kase['setup'], chdir: dir, unsetenv_others: true)
    raise "setup failed: #{kase['setup']}: #{err}" unless st.success?
  end
  args = kase.fetch('args').map { |arg| arg.unpack1('m0') }
  input = (kase['stdin'] || '').unpack1('m0')
  out, err, st = Open3.capture3(env, *command, *args, chdir: dir, stdin_data: input, binmode: true, unsetenv_others: true)
  after = kase['after'] ? Open3.capture2e(env, '/bin/sh', '-c', kase['after'], chdir: dir, unsetenv_others: true).first : ''
  [out, err, st.exitstatus || "signal #{st.termsig}", after]
end

Dir.mktmpdir("#{name}-") do |dir|
  started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  exe = ScriptWorldMrbbcBuild.build(sources: helper.build.map { |path| File.join(root, path) },
                                    output: File.join(dir, name), return_status: helper.status)
  puts format('mrbbc build of %s: %.3f s; %d bytes', name, Process.clock_gettime(Process::CLOCK_MONOTONIC) - started,
              File.size(exe))
  bad = 0
  cases.each_with_index do |kase, i|
    expected = run_side([RbConfig.ruby, reference], kase, root)
    actual = run_side([exe], kase, root)
    next if expected == actual

    bad += 1
    shown = kase['args'].map { |arg| arg.unpack1('m0') }
    puts "DIFF case #{i} #{shown.inspect} env=#{kase.fetch('env', {}).inspect}: Ruby status #{expected[2]}, mrbbc status " \
         "#{actual[2]}; stdout #{expected[0] == actual[0] ? 'same' : 'differs'}, stderr " \
         "#{expected[1] == actual[1] ? 'same' : 'differs'}"
    puts "  Ruby:  #{[expected[0], expected[1], expected[3]].inspect[0, 600]}"
    puts "  mrbbc: #{[actual[0], actual[1], actual[3]].inspect[0, 600]}"
  end
  puts "cases: #{cases.size - bad}/#{cases.size} give the same stdout, stderr and exit status mrbbc as CRuby"
  exit 1 unless bad.zero?
  if bench
    kase = cases.fetch(Integer(bench))
    puts 'benchmark: case ' + bench + ' (best of 5; includes process startup)'
    { 'mrbbc' => [exe], 'CRuby' => [RbConfig.ruby, reference] }.each do |label, command|
      best = Array.new(5) do
        t = Process.clock_gettime(Process::CLOCK_MONOTONIC)
        run_side(command, kase, root)
        Process.clock_gettime(Process::CLOCK_MONOTONIC) - t
      end.min
      puts format('%s: %.6f s', label, best)
    end
  end
end
