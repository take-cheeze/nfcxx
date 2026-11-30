#!/usr/bin/env ruby
# Compare the compiled HIP option CLI with Ruby, including nonzero process statuses and binary arguments.
require 'open3'
require 'rbconfig'
require 'tmpdir'

root = File.expand_path('../..', __dir__)
ruby = RbConfig.ruby
reference = [ruby, File.join(root, 'scripts/nfcxx-emit-hip.rb')]
cases = [[], ['--bogus'], ['plan'], ['plan', '', '-I', '-D', '-U'],
         ['plan', '-O2', '-DA=1', '-isystem', 'headers', '-I/a b', '-UX', '-std=c++20'],
         ['plan', "-I/a\nb", "-DX=1\n-I", "x\n-I", '*', '-I*', '-d', '-u'],
         ['plan', "-I/\xff\xfe".b, "-DX=\xff".b, "\xff-I".b],
         ['plan', *Array.new(512) { |i| i.even? ? "-DVALUE#{i}=#{i}" : '-O2' }]]
checks = 0
check = lambda do |label, condition|
  raise label unless condition
  checks += 1
end
run = lambda do |command, args, env = {}|
  out, err, status = Open3.capture3(env, *command, *args)
  [out.b, err.b, status.exitstatus]
end
expected = cases.map { |args| run.call(reference, args) }
check.call('reference usage must fail with status 2', expected[0][2] == 2 && expected[1][2] == 2)
clock = -> { Process.clock_gettime(Process::CLOCK_MONOTONIC) }
measurements = []
Dir.mktmpdir('mrbbc-hip') do |dir|
  %w[8 4 16].each do |value|
    output = File.join(dir, value)
    start = clock.call
    out, err, status = Open3.capture3({ 'MRBBC_VALUE' => value, 'RT_CFLAGS' => '' }, ruby,
                                    File.join(root, 'scripts/setup-mrbbc-scripts.rb'), '--script=nfcxx-emit-hip', output)
    check.call("build layout #{value}: #{err}", status.success?)
    build_seconds = clock.call - start
    exe = File.join(output, 'nfcxx-emit-hip')
    check.call('setup must print the installed path', out == "#{exe}\n")
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, i|
        actual = run.call([exe], args, 'MRBBC_GC_THRESHOLD' => threshold)
        check.call("layout #{value}, GC=#{threshold.inspect}, case #{i}: #{actual.inspect}", actual == expected[i])
      end
    end
    start = clock.call
    20.times { check.call('timed CLI result differs', run.call([exe], cases[4], 'MRBBC_GC_THRESHOLD' => nil) == expected[4]) }
    measurements << ["mrbbc/#{value}", build_seconds, (clock.call - start) * 1000 / 20, File.size(exe)]
  end
end
start = clock.call
20.times { check.call('timed reference differs', run.call(reference, cases[4]) == expected[4]) }
measurements << ['CRuby', 0, (clock.call - start) * 1000 / 20, nil]
puts "HIP options: #{checks} checks passed"
puts 'backend | build seconds | mean CLI milliseconds (20 runs) | executable bytes'
measurements.each { |name, build, ms, bytes| puts format('%s | %.3f | %.3f | %s', name, build, ms, bytes || '-') }
