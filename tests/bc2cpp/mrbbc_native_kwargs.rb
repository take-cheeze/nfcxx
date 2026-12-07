#!/usr/bin/env ruby
# frozen_string_literal: true

# Native methods called with keyword arguments (tests/mrbbc/native_kwargs): bc2cpp --backend=mrbbc lowers app.rb with
# initialize, level, option, configure and new as native names (BC2CPP_MRBBC_NATIVE), and driver.cpp defines class Gauge
# through the compatibility layer. A native function gets the keywords as one more argument, their Hash, as mruby's C API
# gives them to a format without ':'; a Ruby initialize behind a native-named new still gets them as keywords. Every value
# layout, under GC stress; the output must be expected.txt.
require 'open3'
require 'rbconfig'
require 'shellwords'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_runtime_cache'

root = File.expand_path('../..', __dir__)
dir = File.join(root, 'tests/mrbbc/native_kwargs')
rt = File.join(root, 'tests/mrbbc/runtime')
qbe = ENV.fetch('QBE', File.join(root, 'build/qbe/qbe'))
lower = File.join(root, 'build/mrbbc/mrbbc_lower')
abort 'run scripts/setup-mrbbc.sh and scripts/setup-qbe.sh first' unless [lower, qbe].all? { |p| File.executable?(p) }
onig, onig_status = Open3.capture2(File.join(rt, 'onigmo.sh'))
abort 'onigmo.sh failed' unless onig_status.success?
onig_inc, onig_lib = onig.split("\n")
cc = ENV.fetch('CC', 'cc')
cxx = ENV.fetch('CXX', 'c++')
extra = Shellwords.split(ENV.fetch('RT_CFLAGS', ''))
expected = File.read(File.join(dir, 'expected.txt'))
checks = 0
run = lambda do |*args|
  out, err, status = Open3.capture3(*args)
  abort "#{args.grep(String).first(3).join(' ')}:\n#{out}#{err}" unless status.success?
  checks += 1
  out
end
Dir.mktmpdir('mrbbc-native-kwargs') do |work|
  env = ENV.keys.grep(/\A(?:BC2CPP_|OUT_DIR\z|OUT_SYMBOL\z|ONLY_OWNERS\z|OTHER_OWNERS\z|NATIVE_SRCS\z|FOREIGN_RUBY_SRCS\z)/)
           .to_h { |key| [key, nil] }
  env.merge!('BC2CPP_NO_MRBC' => '1', 'BC2CPP_WORLD_ROOT' => File.join(work, 'no-world'), 'OUT_DIR' => work,
             'OUT_SYMBOL' => 'app', 'BC2CPP_MRBBC_LOWER' => lower,
             'BC2CPP_MRBBC_NATIVE' => 'initialize,level,option,configure,new')
  %w[8 4 16].each do |value|
    base = File.join(work, "app#{value}")
    File.write("#{base}.ir", run.call(env, RbConfig.ruby, File.join(root, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'), '--backend=mrbbc',
                                      "--mrbbc-value=#{value}", File.join(dir, 'app.rb')))
    File.write("#{base}.ssa", run.call(RbConfig.ruby, File.join(root, 'scripts/pathb-qbe-emit.rb'), "#{base}.ir"))
    File.write("#{base}.s", run.call(qbe, "#{base}.ssa"))
    runtime = MrbbcRuntimeCache.object(cc, 'mrbrt.c', ['-std=c99', '-w', "-DMRBBC_VALUE=#{value}", '-DMRBBC_GC_CONSERVATIVE=1',
                                                      '-DMRBBC_GC_THRESHOLD=1', *extra, "-I#{onig_inc}"])
    run.call(cxx, '-std=c++17', '-w', "-DMRBBC_VALUE=#{value}", '-DMRBBC_GC_CONSERVATIVE=1', *extra, "-I#{onig_inc}",
             "-I#{File.join(rt, 'mruby_compat')}", File.join(dir, 'driver.cpp'), "#{base}.s", runtime, onig_lib, '-lm',
             '-o', base)
    out = run.call(base)
    abort "layout #{value}: the output differs from expected.txt:\n#{out}" unless out == expected
    checks += 1
  end
end
puts "mrbbc native keyword arguments: #{checks} checks passed"
