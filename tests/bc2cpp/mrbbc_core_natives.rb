#!/usr/bin/env ruby
# frozen_string_literal: true

# mrbbc_lower --no-core-natives (tests/mrbbc/core_natives): with natives that have a name CORE_FIRST answers, an Array, a String
# or a Hash runs the builtin with no lookup, and the runtime refuses a native method of the name on one of their classes,
# defined before the program starts, later, or by a module included later.
require 'open3'
require 'rbconfig'
require 'shellwords'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_runtime_cache'

root = File.expand_path('../..', __dir__)
dir = File.join(root, 'tests/mrbbc/core_natives')
rt = File.join(root, 'tests/mrbbc/runtime')
lower = File.join(root, 'build/mrbbc/mrbbc_lower')
abort 'run scripts/setup-mrbbc.sh first' unless File.executable?(lower)
onig, onig_status = Open3.capture2(File.join(rt, 'naraku.sh'))
abort 'naraku.sh failed' unless onig_status.success?
onig_inc, onig_lib = onig.split("\n")
cc = ENV.fetch('CC', 'cc')
cxx = ENV.fetch('CXX', 'c++')
extra = Shellwords.split(ENV.fetch('RT_CFLAGS', ''))
checks = 0
check = lambda do |what, ok|
  abort "mrbbc core natives: #{what}" unless ok
  checks += 1
end
run = lambda do |*args|
  out, err, status = Open3.capture3(*args)
  abort "#{args.grep(String).first(3).join(' ')}:\n#{out}#{err}" unless status.success?
  out
end
Dir.mktmpdir('mrbbc-core-natives') do |work|
  rite = File.join(work, 'app.mrb')
  run.call(RbConfig.ruby, File.join(root, 'bc2cpp/tools/mrbc_rb/bin/mrbc_rb'), '-o', rite, File.join(dir, 'app.rb'))
  natives = %w[size push late late? mod dump].map { |n| "--native-method=#{n}" }
  ir = run.call(lower, '--value=8', *natives, '--sym-names', '--no-core-natives', rite)
  check.call('the runtime is not told the names', ir.include?('"mrbbc_core_first_name"'))
  check.call('a native name answers without the flag',
             !run.call(lower, '--value=8', *natives, rite).include?('"mrbbc_core_first_name"'))
  File.write(File.join(work, 'app.ir'), ir)
  File.write(File.join(work, 'app.c'), run.call(RbConfig.ruby, File.join(root, 'scripts/pathb-c-emit.rb'), File.join(work, 'app.ir')))
  defs = ['-DMRBBC_VALUE=8', '-DMRBBC_GC_CONSERVATIVE=1', *extra]
  run.call(cc, '-std=gnu99', '-O1', '-w', *defs, "-I#{rt}", '-c', File.join(work, 'app.c'), '-o', File.join(work, 'app.o'))
  runtime = MrbbcRuntimeCache.object(cc, 'mrbrt.c', ['-std=c99', '-w', *defs, "-I#{onig_inc}"])
  exe = File.join(work, 'app')
  run.call(cxx, '-std=c++17', '-w', *defs, "-I#{onig_inc}", "-I#{File.join(rt, 'mruby_compat')}", File.join(dir, 'driver.cpp'),
           File.join(work, 'app.o'), runtime, onig_lib, '-lm', '-o', exe)
  expected = File.read(File.join(dir, 'expected.txt'))
  { 'late' => 'String', 'module' => 'Array' }.each do |which, cls|
    out = run.call({ 'CASE' => which }, exe)
    want = "#{expected}\"a native method 'size' on the class #{cls} (the program is lowered with --no-core-natives)\"\n"
    check.call("CASE=#{which} gives:\n#{out}", out == want)
  end
  out, err, status = Open3.capture3({ 'CASE' => 'early' }, exe)
  check.call("a native size on Object starts the program:\n#{out}#{err}",
             !status.success? && out.empty? && err.include?("a native method 'size' on the class Array"))
end
puts "mrbbc core natives: #{checks} checks passed"
