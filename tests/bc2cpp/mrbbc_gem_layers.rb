#!/usr/bin/env ruby
# frozen_string_literal: true

# mrbgem layers of mrbbc (docs/notes/mrbbc-pathb.md, "mrbgem layers"): tests/mrbbc/gem_layers/app.rb lowered by bc2cpp
# with every gem (full.txt), without mruby-string-ext, mruby-sprintf, mruby-math, mruby-pack,
# mruby-encoding and mruby-array-ext (and so mruby-hash-ext) (BC2CPP_MRBBC_WITHOUT_GEMS: without.txt), and with
# mruby-print only (BC2CPP_MRBBC_GEMS: print_only.txt), in every value layout, under GC stress; and own_math.rb, whose own
# Math replaces mruby-math's. Also: with every gem the IR has no guard; --list-gems takes a removed gem's dependents out
# and adds a kept gem's dependencies; an unknown gem is a usage error; and, when MRBBC_GEM_LAYERS_MRUBY names an mruby
# tree at the commit the table's header records, that tools/mrbbc/mrbbc_gem_layers.inc is what gen_gem_layers.rb makes
# of it. The full build links the runtime as one object; the others link mrbrt.c and its gem parts compiled apart
# (-DMRBBC_SEPARATE_GEMS=1) without the parts of their removed gems (print_only: none of them), as the script-world
# builder does, and nm checks that each such program has every function of a kept gem's part and none of a removed
# gem's (each part is named after a gem of --list-gems). The gems a program can leave out (mrbbc_lower --unused-gems):
# app.rb built with BC2CPP_MRBBC_UNUSED_GEMS=1 prints what the full build does with no gem guard in its IR, and links
# without the parts of the gems it leaves out; a program that makes Symbols at run time and sends them keeps every gem,
# one that names a gem's method or class keeps that gem, and an open-world module (--module) keeps every gem.
require 'open3'
require 'rbconfig'
require 'shellwords'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_runtime_cache'

root = File.expand_path('../..', __dir__)
dir = File.join(root, 'tests/mrbbc/gem_layers')
rt = File.join(root, 'tests/mrbbc/runtime')
codegen = File.join(root, 'scripts/mrbbc-codegen')
lower = File.join(root, 'build/mrbbc/mrbbc_lower')
abort 'run scripts/setup-mrbbc.sh first' unless File.executable?(lower)
abort 'no code generator (above)' unless system(codegen, '--check')
onig, onig_status = Open3.capture2(File.join(rt, 'naraku.sh'))
abort 'naraku.sh failed' unless onig_status.success?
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
# the functions an object or a program defines (nm's T and t; with weak: W and w too)
nm = ENV.fetch('NM', 'nm')
functions = lambda do |file, weak: false|
  out, err, status = Open3.capture3(nm, '--defined-only', file)
  abort "#{nm} #{file}: #{err}" unless status.success?
  types = weak ? /\A[TtWw]\z/ : /\A[Tt]\z/
  out.lines.filter_map { |line| (f = line.split).size == 3 && f[1].match?(types) ? f[2] : nil }.uniq
end

# the gems a build keeps (--list-gems), and the refusal of an unknown gem
listed = ->(*args) { run.call(lower, *args, '--list-gems').lines.map(&:chomp) }
without_fiber = listed.call('--without-gem=fiber')
check.call((%w[-mruby-fiber -mruby-enumerator -mruby-enum-lazy -mruby-stringio] - without_fiber).empty?,
           "--without-gem=fiber keeps a gem that depends on mruby-fiber:\n#{without_fiber.join("\n")}")
kept = listed.call('--gems=enumerator').reject { |g| g.start_with?('-') }
check.call(kept.sort == %w[mruby-enumerator mruby-fiber], "--gems=enumerator keeps #{kept.inspect}")
# each gem part of the runtime is named after a gem of the lowering's table (its list of gems comes from the file names)
unknown = MrbbcRuntimeCache::GEM_PARTS.keys - listed.call
check.call(unknown.empty?, "a gem part of the runtime names no gem of mrbbc_lower --list-gems: #{unknown}")
_, err, status = Open3.capture3(lower, '--without-gem=no-such-gem', '--list-gems')
check.call(status.exitstatus == 2 && err.include?("unknown mrbgem 'no-such-gem'"), "an unknown gem: #{status.inspect} #{err}")

# the generated table matches the mruby tree it was made from (opt-in: the table is mrbbc's own data, no tree is checked out here)
unless (tree = ENV.fetch('MRBBC_GEM_LAYERS_MRUBY', '')).empty?
  table = run.call(RbConfig.ruby, File.join(root, 'tools/mrbbc/gen_gem_layers.rb'), tree)
  check.call(table == File.read(File.join(root, 'tools/mrbbc/mrbbc_gem_layers.inc')),
             "tools/mrbbc/mrbbc_gem_layers.inc differs from #{tree}: ruby tools/mrbbc/gen_gem_layers.rb #{tree} > tools/mrbbc/mrbbc_gem_layers.inc")
end

without = { 'BC2CPP_MRBBC_WITHOUT_GEMS' => 'string-ext,sprintf,mruby-math,pack,encoding,array-ext' }
builds = {
  'full' => ['app.rb', {}, nil],
  'without' => ['app.rb', without, nil],
  'print_only' => ['app.rb', { 'BC2CPP_MRBBC_GEMS' => 'print' }, nil],
  'own_math' => ['own_math.rb', without, "8\nNoMethodError: undefined method 'swapcase' for String\n"],
  'unused' => ['app.rb', { 'BC2CPP_MRBBC_UNUSED_GEMS' => '1' }, nil]
}
Dir.mktmpdir('mrbbc-gem-layers') do |work|
  env = ENV.keys.grep(/\A(?:BC2CPP_|OUT_DIR\z|OUT_SYMBOL\z|ONLY_OWNERS\z|OTHER_OWNERS\z|NATIVE_SRCS\z|FOREIGN_RUBY_SRCS\z)/)
           .to_h { |key| [key, nil] }
  env.merge!('BC2CPP_NO_MRBC' => '1', 'BC2CPP_WORLD_ROOT' => File.join(work, 'no-world'), 'OUT_DIR' => work,
             'OUT_SYMBOL' => 'app', 'BC2CPP_MRBBC_LOWER' => lower)
  gem_args = {
    'full' => [],
    'without' => %w[--without-gem=string-ext --without-gem=sprintf --without-gem=mruby-math --without-gem=pack
                    --without-gem=encoding --without-gem=array-ext],
    'print_only' => %w[--gems=print]
  }
  gem_args['own_math'] = gem_args['without']
  # --unused-gems: what a program names keeps its gem; a Symbol made at run time and sent keeps every gem
  unused_of = lambda do |source, *args|
    rb = File.join(work, 'probe.rb')
    File.write(rb, source)
    run.call(RbConfig.ruby, File.join(root, 'bc2cpp/tools/mrbc_rb/bin/mrbc_rb'), '-o', "#{rb}.mrb", rb)
    out, err, status = Open3.capture3(lower, *args, '--unused-gems', "#{rb}.mrb")
    check.call(status.success?, "--unused-gems: #{err}")
    [out.lines.map(&:chomp), err]
  end
  plain, = unused_of.call("puts [1, 2].size\n")
  check.call((%w[mruby-sprintf mruby-math mruby-pack mruby-time mruby-random] - plain).empty?,
             "a program that names none of them keeps #{(%w[mruby-sprintf mruby-math mruby-pack mruby-time mruby-random] - plain)}")
  named, = unused_of.call("puts format('%d', 1)\nputs Math.sqrt(4)\nputs 'ab'.swapcase\nputs Time.now.year\n")
  check.call((%w[mruby-sprintf mruby-math mruby-string-ext mruby-time] & named).empty?,
             "a program leaves out a gem it names: #{(%w[mruby-sprintf mruby-math mruby-string-ext mruby-time] & named)}")
  dynamic, why = unused_of.call("puts 1.send(gets.to_s.chomp.to_sym)\n")
  check.call(dynamic.empty? && why.include?('every gem kept'), "a sent Symbol made at run time leaves out #{dynamic}: #{why}")
  open_world, why = unused_of.call("puts [1, 2].size\n", '--module=0,0')
  check.call(open_world.empty? && why.include?('--module'), "an open-world module leaves out #{open_world}: #{why}")
  removed = gem_args.transform_values { |args| MrbbcRuntimeCache.removed_gems(lower, args) }
  check.call((MrbbcRuntimeCache::GEM_PARTS.keys - removed['print_only']).empty?,
             "--gems=print keeps a gem part of the runtime: #{removed['print_only'].inspect}")
  # without array-ext, its dependent hash-ext goes too
  check.call((%w[mruby-string-ext mruby-sprintf mruby-math mruby-pack mruby-encoding mruby-array-ext mruby-hash-ext] -
              removed['without']).empty?, "the build without gems keeps some of them: #{removed['without'].inspect}")
  %w[8 4 16].each do |value|
    cflags = ['-std=c99', '-w', "-DMRBBC_VALUE=#{value}", '-DMRBBC_GC_CONSERVATIVE=1', '-DMRBBC_GC_THRESHOLD=1', *extra,
              "-I#{onig_inc}"]
    runtime = { 'full' => [MrbbcRuntimeCache.object(cc, 'mrbrt.c', cflags)] }
    builds.each_key { |name| runtime[name] ||= MrbbcRuntimeCache.runtime_objects(cc, cflags, removed: removed[name]) if removed[name] }
    # the functions each gem part defines, without the names mrbrt.c also has (its weak stand-ins, which a program links
    # in place of a removed part's)
    core, *parts = MrbbcRuntimeCache.runtime_objects(cc, cflags)
    core_functions = functions.call(core, weak: true)
    part_functions = MrbbcRuntimeCache::GEM_PARTS.keys.zip(parts).to_h do |gem, object|
      [gem, functions.call(object) - core_functions]
    end
    # every function a part defines, its weak stand-ins' names too: a kept part's are the program's own (strong) functions
    # (mruby-array-ext's one function, ary_fill, has a stand-in)
    part_all = MrbbcRuntimeCache::GEM_PARTS.keys.zip(parts).to_h { |gem, object| [gem, functions.call(object)] }
    driver = File.join(work, "driver#{value}.o")
    run.call(cc, '-std=c99', '-w', "-DMRBBC_VALUE=#{value}", *extra, '-c', File.join(rt, 'driver.c'), '-o', driver)
    builds.each do |name, (program, gems, expected)|
      base = File.join(work, "#{name}#{value}")
      # app.rb defines String#swapcase again, which the closed world otherwise refuses
      redef = program == 'app.rb' ? { 'BC2CPP_MRBBC_ALLOW_CORE_REDEF' => '1' } : {}
      ir = run.call(env.merge(gems, redef), RbConfig.ruby, File.join(root, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'),
                    "--mrbbc-value=#{value}", File.join(dir, program))
      check.call(!ir.include?('mrbbc_gem_'), 'the IR of a build with every gem has a gem guard') if name == 'full'
      if name == 'unused'
        # the program's own lowering took its unused gems out: it guards no send, and links without their parts
        check.call(!ir.include?('mrbbc_gem_guard'), 'the IR of the build without the unused gems has a gem guard')
        removed['unused'] = MrbbcRuntimeCache.removed_gems(lower, ['--without-unused-gems', File.join(work, 'app.mrb')])
        check.call(!removed['unused'].empty? && (removed['unused'] & %w[mruby-string-ext mruby-sprintf mruby-math]).empty?,
                   "the gems app.rb can leave out: #{removed['unused']}")
        runtime['unused'] = MrbbcRuntimeCache.runtime_objects(cc, cflags, removed: removed['unused'])
      end
      File.write("#{base}.ir", ir)
      File.write("#{base}.ssa", run.call(RbConfig.ruby, File.join(root, 'scripts/pathb-qbe-emit.rb'), "#{base}.ir"))
      File.write("#{base}.s", run.call(codegen, "#{base}.ssa"))
      run.call(cc, "#{base}.s", *runtime[name], driver, onig_lib, *extra, '-lm', '-o', base)
      unless name == 'full'
        # the program has the code of the gem parts its build keeps, and none of a removed gem's
        linked = functions.call(base)
        part_functions.each do |gem, names|
          if removed[name].include?(gem)
            check.call((names & linked).empty?,
                       "#{name}, layout #{value}: #{gem} is removed, but the program has #{(names & linked).first(5)}")
          else
            all = part_all.fetch(gem)
            check.call(!all.empty? && (all - linked).empty?,
                       "#{name}, layout #{value}: #{gem} is kept, but the program lacks #{(all - linked).first(5)}")
          end
        end
      end
      out = run.call(base)
      want = expected || File.read(File.join(dir, "#{name == 'unused' ? 'full' : name}.txt"))
      # the driver prints the program's value (nil) last
      check.call(out == "#{want}nil\n", "#{name}, layout #{value}: the output differs from the expected:\n#{out}")
    end
  end
end
puts "mrbbc gem layers: #{checks} checks passed"
