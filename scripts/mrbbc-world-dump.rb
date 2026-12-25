#!/usr/bin/env ruby
# frozen_string_literal: true

# mrbbc-world-dump.rb SCRIPT -o DIR [--entry Owner#name] [--until exit] [--gems=GEM,...] [--without-gem=GEM ...] [-- ARGS...]
#
# The world dump of a Ruby program (docs/notes/mrbbc-world-dump.md): its classes, modules, methods and constants as its boot
# left them, in stacked layers. The program runs in nfcast-rb (lib/ast/rb) until the entry method starts (Owner#name,
# Owner.name, or name for a method of Object; without --entry, until it exits), and the runtime writes the app layer then.
# The layers under it come from mrbbc_lower's gem table: the core, then each gem of the build (--gems / --without-gem, as
# mrbbc_lower takes them), each with the digest of its content and of the layers it stands on. They do not depend on the
# program, so they are cached (MRBBC_WORLD_CACHE, default ~/.cache/nfcxx-mrbbc-world) and shared by every program.
#
# The run also traces the reflective call sites of the method bodies (send, public_send, method, respond_to? and the others
# with a name argument; mrbbc_lower --trace-reflection): the names each was called with, as reflective_sites. They cover the
# boot; with --until exit (MRBBC_WORLD_DUMP_UNTIL=exit) the world is still the one at the entry, but the program runs on to
# its end and the trace covers that run too ("trace": "exit"). A trace is what one run did, not what every run does: bc2cpp
# takes its names as a site's roots only under BC2CPP_WORLD_TRUST_TRACE=1.
#
# DIR gets:
#   layers/core.json, layers/GEM.json  the lower layers (copies of the cached ones)
#   app.json                           the runtime's dump (the app layer)
#   world.json                         the stack merged: every class with its methods and constants, each tagged with
#                                      the layer that defined it ("core", a gem, or "app"), the stack with its digests,
#                                      and the entry, the methods the boot ran and the reflective sites
#
# Tools: MRBC (mrbc_rb; run under bundle exec, as tests/nfcast-rb/run.sh does), MRBBC_LOWER (built into the cache when
# unset) and NFCAST_RB (built into the cache by scripts/nfcast-rb-build.rb when unset).
require 'digest'
require 'fileutils'
require 'json'
require 'open3'
require 'optparse'
require 'rbconfig'

module MrbbcWorldDump
  ROOT = File.expand_path('..', __dir__)
  LOWER_SOURCES = %w[mrb_rite.cpp mrb_lower.cpp mrbbc_lower_main.cpp mrb_lower.hpp mrb_rite.hpp mrb_gems.hpp
                     mrbbc_gem_layers.inc ../common/pathb_text.hpp
                     mrb_lower_passes.hpp mrb_lower_send.hpp mrb_lower_plans.hpp mrb_lower_insn.hpp]
                  .map { |f| File.join(ROOT, 'tools/mrbbc', f) }.freeze
  FORMAT = 1

  module_function

  def cache_root
    dir = ENV['MRBBC_WORLD_CACHE'] || File.join(ENV['XDG_CACHE_HOME'] || File.join(Dir.home, '.cache'), 'nfcxx-mrbbc-world')
    FileUtils.mkdir_p(dir, mode: 0o700)
    st = File.stat(dir)
    raise "#{dir}: not owned by this user" unless st.owned?
    raise "#{dir}: writable by others" if (st.mode & 0o022) != 0

    dir
  end

  def run!(*cmd, **opts)
    out, err, st = Open3.capture3(*cmd, **opts)
    raise "#{cmd.first(2).join(' ')} failed (#{st.exitstatus}): #{err.strip}" unless st.success?

    out
  end

  def digest_of(files, extra = '')
    d = Digest::SHA256.new
    d << extra << "\0"
    files.sort.each { |f| d << f << "\0" << File.binread(f) << "\0" }
    d.hexdigest
  end

  # mrbbc_lower: MRBBC_LOWER, or one built from the sources into the cache (keyed by their digest)
  def lower_tool
    return ENV['MRBBC_LOWER'] if ENV['MRBBC_LOWER'] && !ENV['MRBBC_LOWER'].empty?

    exe = File.join(cache_root, "mrbbc_lower-#{digest_of(LOWER_SOURCES)[0, 24]}")
    unless File.executable?(exe)
      src = File.join(ROOT, 'tools/mrbbc')
      tmp = "#{exe}.#{Process.pid}"
      run!(ENV.fetch('CXX', 'c++'), '-std=c++17', '-O1', "-I#{src}", '-o', tmp,
           *%w[mrb_rite.cpp mrb_lower.cpp mrbbc_lower_main.cpp].map { |f| File.join(src, f) })
      File.rename(tmp, exe)
    end
    exe
  end

  # nfcast-rb: NFCAST_RB, or one built into the cache (keyed by its sources and the runtime's)
  def nfcast_tool
    return ENV['NFCAST_RB'] if ENV['NFCAST_RB'] && !ENV['NFCAST_RB'].empty?

    files = Dir[File.join(ROOT, 'lib/ast/rb/*')] + Dir[File.join(ROOT, 'tests/mrbbc/runtime/*.{c,h,inc}')] +
            [File.join(ROOT, 'scripts/nfcast-rb-build.rb')]
    exe = File.join(cache_root, "nfcast-rb-#{digest_of(files, ENV.fetch('MRBBC_VALUE', '8') + ENV.fetch('RT_CFLAGS', ''))[0, 24]}")
    unless File.executable?(exe)
      tmp = "#{exe}.#{Process.pid}"
      run!(RbConfig.ruby, File.join(ROOT, 'scripts/nfcast-rb-build.rb'), tmp)
      File.rename(tmp, exe)
    end
    exe
  end

  def gem_flags(gems, without)
    flags = []
    flags << "--gems=#{gems.join(',')}" if gems
    without.each { |g| flags << "--without-gem=#{g}" }
    flags
  end

  # The gems of the build, in an order where each comes after the gems it depends on, and the removed ones.
  def build_gems(lower, flags)
    listing = run!(lower, *flags, '--list-gems').split("\n")
    [listing.reject { |g| g.start_with?('-') }, listing.select { |g| g.start_with?('-') }.map { |g| g[1..] }]
  end

  # One lower layer from the cache (made on its first use): its JSON with "digest" (of its own content) and "base" (the
  # layers it stands on, with their digests).
  def layer(lower, name, table_digest, memo)
    return memo[name] if memo[name]

    dir = File.join(cache_root, 'layers', table_digest)
    path = File.join(dir, "#{name}.json")
    unless File.file?(path)
      raw = JSON.parse(run!(lower, "--dump-layer=#{name}"))
      bases = name == 'core' ? [] : ['core', *raw.fetch('deps')]
      raw['base'] = bases.map { |b| { 'layer' => b, 'digest' => layer(lower, b, table_digest, memo).fetch('digest') } }
      raw['digest'] = Digest::SHA256.hexdigest(JSON.generate(raw.reject { |k, _| k == 'digest' }))
      FileUtils.mkdir_p(dir)
      tmp = "#{path}.#{Process.pid}"
      File.write(tmp, JSON.pretty_generate(raw) + "\n")
      File.rename(tmp, path)
    end
    memo[name] = JSON.parse(File.read(path)).merge('path' => path)
  end

  # The stack merged into one world: classes by name, each method and constant tagged with its layer.
  def merge(stack, app, removed)
    classes = {}
    entry = lambda do |name, layer|
      classes[name] ||= { 'name' => name, 'layer' => layer, 'reopened_in' => [], 'methods' => [],
                          'singleton_methods' => [], 'constants' => [], 'singleton_constants' => [] }
      c = classes[name]
      c['reopened_in'] << layer unless c['layer'] == layer || c['reopened_in'].include?(layer)
      c
    end
    stack.each do |l|
      name = l.fetch('layer')
      l.fetch('classes').each do |k|
        c = entry.call(k.fetch('name'), name)
        c['kind'] ||= k['kind']
        c['ancestors'] ||= k['ancestors']
      end
      l.fetch('methods').each do |m|
        c = entry.call(m.fetch('owner'), name)
        (m['singleton'] ? c['singleton_methods'] : c['methods']) << { 'name' => m.fetch('name'), 'layer' => name }
      end
    end
    app.fetch('classes').each do |k|
      c = entry.call(k.fetch('name'), k['builtin'] && classes.key?(k['name']) ? classes[k['name']]['layer'] : 'app')
      c['reopened_in'] << 'app' if c['layer'] != 'app' && !c['reopened_in'].include?('app') && program_part?(k)
      %w[kind super includes prepends extends struct_members data_members].each { |f| c[f] = k[f] if k.key?(f) }
      %w[methods singleton_methods].each do |f|
        # the runtime lists the newest first: the world has them in the order they were defined
        k.fetch(f).reverse_each { |m| c[f] << m.merge('layer' => 'app') }
      end
      %w[constants singleton_constants].each do |f|
        k.fetch(f).reverse_each { |m| c[f] << m.merge('layer' => 'app') }
      end
    end
    { 'format' => FORMAT, 'kind' => 'mrbbc-world', 'layer' => 'world',
      'stack' => stack.map { |l| { 'layer' => l['layer'], 'digest' => l['digest'], 'base' => l['base'] } } +
                 [{ 'layer' => 'app', 'digest' => app['digest'] }],
      'removed_gems' => removed, 'at' => app['at'], 'entry' => app['entry'], 'entry_reached' => app['entry_reached'],
      'entered' => app['entered'], 'gems' => app['gems'], 'trace' => app['trace'],
      'reflective_sites' => app.fetch('reflective_sites', []), 'classes' => classes.values }
  end

  def program_part?(k)
    %w[methods singleton_methods constants singleton_constants includes prepends extends].any? { |f| !k.fetch(f, []).empty? }
  end

  def main(argv)
    out = nil
    entry = nil
    gems = nil
    without = []
    until_exit = false
    parser = OptionParser.new do |o|
      o.banner = 'usage: mrbbc-world-dump.rb SCRIPT -o DIR [--entry Owner#name] [--until exit] [--gems=GEM,...] ' \
                 '[--without-gem=GEM] [-- ARGS...]'
      o.on('-o DIR') { |v| out = v }
      o.on('--entry SPEC') { |v| entry = v }
      o.on('--until WHEN', %w[entry exit]) { |v| until_exit = v == 'exit' }
      o.on('--gems LIST') { |v| gems = v.split(',') }
      o.on('--without-gem GEM') { |v| without << v }
    end
    args = parser.parse(argv)
    script = args.shift
    abort parser.banner unless script && out

    lower = lower_tool
    flags = gem_flags(gems, without)
    kept, removed = build_gems(lower, flags)
    table_digest = digest_of([File.join(ROOT, 'tools/mrbbc/mrbbc_gem_layers.inc')])[0, 24]
    memo = {}
    stack = ['core', *kept].map { |g| layer(lower, g, table_digest, memo) }
    # the gems a kept gem depends on come first (the table's order is by name)
    order = []
    visit = lambda do |l|
      next if order.include?(l)

      l.fetch('base').each { |b| visit.call(memo.fetch(b['layer'])) }
      order << l
    end
    stack.each { |l| visit.call(l) }

    FileUtils.mkdir_p(File.join(out, 'layers'))
    order.each { |l| FileUtils.cp(l['path'], File.join(out, 'layers', "#{l['layer']}.json")) }

    work = File.join(out, '.work')
    FileUtils.mkdir_p(work)
    rite = File.join(work, 'program.rite')
    ir = File.join(work, 'program.ir')
    mrbc = ENV['MRBC'] || File.join(ROOT, 'bc2cpp/tools/mrbc_rb/bin/mrbc_rb')
    run!(mrbc, '-o', rite, script)
    # --no-inline-calls: the run records each method it enters and stops when the entry starts; a callee lowered as its
    # body (CALL_INLINE) is entered nowhere
    # (every method's start is seen: no call lowered as the callee's body, and none of a method's fast code)
    File.write(ir, run!(lower, *flags, '--sym-names', '--trace-reflection', '--no-inline-calls', '--no-fast-entry', rite))
    app_path = File.join(out, 'app.json')
    File.delete(app_path) if File.exist?(app_path)
    env = { 'MRBBC_WORLD_DUMP' => File.expand_path(app_path), 'MRBBC_WORLD_DUMP_AT' => entry || 'exit',
            'NFCAST_RB_TIER' => 'off', 'MRBBC_WORLD_DUMP_UNTIL' => until_exit ? 'exit' : nil }
    # the program runs as it would: its output is its own (the dump goes to the file)
    system(env, nfcast_tool, ir, *args, chdir: File.dirname(File.expand_path(script)))
    abort "mrbbc-world-dump: the run wrote no dump (#{app_path})" unless File.file?(app_path)

    app = JSON.parse(File.read(app_path))
    app['digest'] = Digest::SHA256.file(app_path).hexdigest
    warn "mrbbc-world-dump: the entry #{entry} was never called (dumped at exit)" if entry && !app['entry_reached']
    File.write(File.join(out, 'world.json'), JSON.pretty_generate(merge(order, app, removed)) + "\n")
    FileUtils.rm_rf(work)
    0
  end
end

exit(MrbbcWorldDump.main(ARGV)) if $PROGRAM_NAME == __FILE__
