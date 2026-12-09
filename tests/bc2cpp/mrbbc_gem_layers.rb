#!/usr/bin/env ruby
# frozen_string_literal: true

# mrbgem layers of mrbbc (docs/notes/mrbbc-pathb.md, "mrbgem layers"): tests/mrbbc/gem_layers/app.rb lowered by bc2cpp
# --backend=mrbbc with every gem (full.txt), without mruby-string-ext, mruby-sprintf and mruby-math
# (BC2CPP_MRBBC_WITHOUT_GEMS: without.txt), and with mruby-print only (BC2CPP_MRBBC_GEMS: print_only.txt), in every value
# layout, under GC stress; and own_math.rb, whose own Math replaces mruby-math's. Also: with every gem the IR has no
# guard; --list-gems takes a removed gem's dependents out and adds a kept gem's dependencies; an unknown gem is a usage
# error; and, when MRBBC_GEM_LAYERS_MRUBY names an mruby tree at the commit the table's header records, that
# tools/mrbbc/mrbbc_gem_layers.inc is what gen_gem_layers.rb makes of it. The full
# build links the runtime as one object; the others link mrbrt.c and its gem parts compiled apart (-DMRBBC_SEPARATE_GEMS=1)
# without the parts of their removed gems (print_only: none of them), as the script-world builder does.
require 'open3'
require 'rbconfig'
require 'shellwords'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_runtime_cache'

root = File.expand_path('../..', __dir__)
dir = File.join(root, 'tests/mrbbc/gem_layers')
rt = File.join(root, 'tests/mrbbc/runtime')
qbe = ENV.fetch('QBE', File.join(root, 'build/qbe/qbe'))
lower = File.join(root, 'build/mrbbc/mrbbc_lower')
abort 'run scripts/setup-mrbbc.sh and scripts/setup-qbe.sh first' unless [lower, qbe].all? { |p| File.executable?(p) }
onig, onig_status = Open3.capture2(File.join(rt, 'onigmo.sh'))
abort 'onigmo.sh failed' unless onig_status.success?
onig_inc, onig_lib = onig.split("\n")
cc = ENV.fetch('CC', 'cc')
extra = Shellwords.split(ENV.fetch('RT_CFLAGS', ''))
checks = 0
run = lambda do |*args|
  out, err, status = Open3.capture3(*args)
  abort "#{args.grep(String).first(3).join(' ')}:\n#{out}#{err}" unless status.success?
  checks += 1
  out
end
check = lambda do |ok, what|
  abort "mrbbc gem layers: #{what}" unless ok
  checks += 1
end

# the gems a build keeps (--list-gems), and the refusal of an unknown gem
listed = ->(*args) { run.call(lower, *args, '--list-gems').lines.map(&:chomp) }
without_fiber = listed.call('--without-gem=fiber')
check.call((%w[-mruby-fiber -mruby-enumerator -mruby-enum-lazy -mruby-stringio] - without_fiber).empty?,
           "--without-gem=fiber keeps a gem that depends on mruby-fiber:\n#{without_fiber.join("\n")}")
kept = listed.call('--gems=enumerator').reject { |g| g.start_with?('-') }
check.call(kept.sort == %w[mruby-enumerator mruby-fiber], "--gems=enumerator keeps #{kept.inspect}")
_, err, status = Open3.capture3(lower, '--without-gem=no-such-gem', '--list-gems')
check.call(status.exitstatus == 2 && err.include?("unknown mrbgem 'no-such-gem'"), "an unknown gem: #{status.inspect} #{err}")

# the generated table matches the mruby tree it was made from (opt-in: the table is mrbbc's own data, no tree is checked out here)
unless (tree = ENV.fetch('MRBBC_GEM_LAYERS_MRUBY', '')).empty?
  table = run.call(RbConfig.ruby, File.join(root, 'tools/mrbbc/gen_gem_layers.rb'), tree)
  check.call(table == File.read(File.join(root, 'tools/mrbbc/mrbbc_gem_layers.inc')),
             "tools/mrbbc/mrbbc_gem_layers.inc differs from #{tree}: ruby tools/mrbbc/gen_gem_layers.rb #{tree} > tools/mrbbc/mrbbc_gem_layers.inc")
end

without = { 'BC2CPP_MRBBC_WITHOUT_GEMS' => 'string-ext,sprintf,mruby-math' }
builds = {
  'full' => ['app.rb', {}, nil],
  'without' => ['app.rb', without, nil],
  'print_only' => ['app.rb', { 'BC2CPP_MRBBC_GEMS' => 'print' }, nil],
  'own_math' => ['own_math.rb', without, "8\nNoMethodError: undefined method 'swapcase' for String\n"]
}
Dir.mktmpdir('mrbbc-gem-layers') do |work|
  env = ENV.keys.grep(/\A(?:BC2CPP_|OUT_DIR\z|OUT_SYMBOL\z|ONLY_OWNERS\z|OTHER_OWNERS\z|NATIVE_SRCS\z|FOREIGN_RUBY_SRCS\z)/)
           .to_h { |key| [key, nil] }
  env.merge!('BC2CPP_NO_MRBC' => '1', 'BC2CPP_WORLD_ROOT' => File.join(work, 'no-world'), 'OUT_DIR' => work,
             'OUT_SYMBOL' => 'app', 'BC2CPP_MRBBC_LOWER' => lower)
  gem_args = {
    'full' => [], 'without' => %w[--without-gem=string-ext --without-gem=sprintf --without-gem=mruby-math],
    'print_only' => %w[--gems=print]
  }
  gem_args['own_math'] = gem_args['without']
  removed = gem_args.transform_values { |args| MrbbcRuntimeCache.removed_gems(lower, args) }
  check.call((MrbbcRuntimeCache::GEM_PARTS.keys - removed['print_only']).empty?,
             "--gems=print keeps a gem part of the runtime: #{removed['print_only'].inspect}")
  %w[8 4 16].each do |value|
    cflags = ['-std=c99', '-w', "-DMRBBC_VALUE=#{value}", '-DMRBBC_GC_CONSERVATIVE=1', '-DMRBBC_GC_THRESHOLD=1', *extra,
              "-I#{onig_inc}"]
    runtime = { 'full' => [MrbbcRuntimeCache.object(cc, 'mrbrt.c', cflags)] }
    builds.each_key { |name| runtime[name] ||= MrbbcRuntimeCache.runtime_objects(cc, cflags, removed: removed[name]) }
    driver = File.join(work, "driver#{value}.o")
    run.call(cc, '-std=c99', '-w', "-DMRBBC_VALUE=#{value}", *extra, '-c', File.join(rt, 'driver.c'), '-o', driver)
    builds.each do |name, (program, gems, expected)|
      base = File.join(work, "#{name}#{value}")
      ir = run.call(env.merge(gems), RbConfig.ruby, File.join(root, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'), '--backend=mrbbc',
                    "--mrbbc-value=#{value}", File.join(dir, program))
      check.call(!ir.include?('mrbbc_gem_'), 'the IR of a build with every gem has a gem guard') if name == 'full'
      File.write("#{base}.ir", ir)
      File.write("#{base}.ssa", run.call(RbConfig.ruby, File.join(root, 'scripts/pathb-qbe-emit.rb'), "#{base}.ir"))
      File.write("#{base}.s", run.call(qbe, "#{base}.ssa"))
      run.call(cc, "#{base}.s", *runtime[name], driver, onig_lib, *extra, '-lm', '-o', base)
      out = run.call(base)
      want = expected || File.read(File.join(dir, "#{name}.txt"))
      # the driver prints the program's value (nil) last
      check.call(out == "#{want}nil\n", "#{name}, layout #{value}: the output differs from the expected:\n#{out}")
    end
  end
end
puts "mrbbc gem layers: #{checks} checks passed"
