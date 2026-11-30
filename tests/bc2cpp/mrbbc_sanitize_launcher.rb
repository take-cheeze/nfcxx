#!/usr/bin/env ruby
# Check the installed CLI's status/diagnostics and isolate launcher freshness/bootstrap behavior in a temporary tree.
require 'fileutils'
require 'open3'
require 'rbconfig'
require 'tmpdir'

root = File.expand_path('../..', __dir__)
launcher = File.join(root, 'scripts/nfcxx-sanitize')
checks = 0
[[], ['wrong'], ['check'], ['check', 'undefined'], ['check', 'address', '0'],
 ['check', '', '1'], ['check', 'undefined', '0'], ['check', 'bounds,', '1'], ['check', 'bounds', '0', 'extra']].each do |args|
  expected, error, reference = Open3.capture3(RbConfig.ruby, File.join(root, 'scripts/nfcxx-sanitize.rb'), *args)
  out, err, status = Open3.capture3({ 'NFCXX_SANITIZE_BACKEND' => 'mrbbc' }, launcher, *args)
  raise "installed sanitizer #{args.inspect}: #{out.inspect} #{err}" unless [out, err, status.exitstatus] == [expected, error, reference.exitstatus]
  checks += 1
end
Dir.mktmpdir('mrbbc-sanitize-launcher') do |dir|
  scripts = File.join(dir, 'scripts')
  FileUtils.mkdir_p(scripts)
  %w[nfcxx-sanitize nfcxx-sanitize.rb nfcxx-sanitize-core.rb nfcxx-sanitize-main.rb].each do |name|
    FileUtils.cp(File.join(root, 'scripts', name), scripts)
  end
  File.chmod(0o755, File.join(scripts, 'nfcxx-sanitize'))
  run = lambda do |backend, expected_out, expected_status, message = nil|
    out, err, status = Open3.capture3({ 'NFCXX_SANITIZE_BACKEND' => backend, 'RUBY' => RbConfig.ruby },
                                    File.join(scripts, 'nfcxx-sanitize'), 'check', 'undefined', '0')
    raise "launcher #{backend.inspect}: #{out.inspect} #{err}" unless out == expected_out && status.exitstatus == expected_status && (message ? err.include?(message) : err.empty?)
    checks += 1
  end
  run.call(nil, '', 0) # default auto bootstraps with Ruby when no binary exists
  run.call('mrbbc', '', 1, 'missing or stale')
  exe = File.join(dir, 'build/mrbbc-scripts/nfcxx-sanitize')
  FileUtils.mkdir_p(File.dirname(exe))
  File.write(exe, "#!/bin/sh\nprintf native-probe\nexit 7\n")
  File.chmod(0o755, exe)
  baseline = Time.at(1_600_000_000)
  Dir.glob(File.join(scripts, '*')).each { |path| File.utime(baseline, baseline, path) }
  File.utime(baseline + 10, baseline + 10, exe)
  run.call('auto', 'native-probe', 7)
  run.call('mrbbc', 'native-probe', 7)
  run.call('ruby', '', 0)
  run.call('invalid', '', 2, 'must be auto, ruby or mrbbc')
  core = File.join(scripts, 'nfcxx-sanitize-core.rb')
  File.utime(baseline + 20, baseline + 20, core)
  run.call('auto', '', 0)
  run.call('mrbbc', '', 1, 'missing or stale')
  File.utime(baseline, baseline, core)
  runtime = File.join(dir, 'tests/mrbbc/runtime/mrbrt.c')
  FileUtils.mkdir_p(File.dirname(runtime))
  File.write(runtime, 'runtime freshness probe')
  File.utime(baseline + 20, baseline + 20, runtime)
  run.call('auto', '', 0)
  run.call('mrbbc', '', 1, 'missing or stale')
end
puts "sanitizer launcher: #{checks} checks passed"
