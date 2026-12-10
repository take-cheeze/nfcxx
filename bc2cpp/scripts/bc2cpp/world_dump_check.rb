#!/usr/bin/env ruby
# frozen_string_literal: true

# BC2CPP_WORLD_DUMP (tools/bc2cpp/world_dump.rb; nfcxx's docs/notes/mrbbc-world-dump.md): the world dump of a program's boot
# as the roots of the main-root reachability (MainReachability), in place of a host AST manifest.
#
#   - the dump's roots are the entry's name, the methods the boot ran and the names a define_method, a run-time attr_* or an
#     alias gave a body; a manifest's roots join them;
#   - a dump that is not one, or whose entry never ran, is refused;
#   - with the dump, a reflective send of the boot (the top level and the class bodies) is a note: the pass prunes the
#     bodies nothing reaches from the entry; without it the same send keeps every body;
#   - the pass leaves out only the unregistered bodies (a registered name stays callable), and any body nothing reaches in a
#     build that keeps the bytecode (BC2CPP_BYTECODE_KEPT=1, the script world: MainReachability.prunable_keys);
#   - a reflective send in a method body still keeps every body;
#   - the dump's trace of the reflective sites in method bodies (reflective_sites): a traced site, found in this compile's
#     bytecode by its body, the path to its irep and its address, is bounded by its traced names under
#     BC2CPP_WORLD_TRUST_TRACE=1 (the pass prunes what those names do not reach), and keeps every body without it, which
#     the result's would_prune reports; a trace that stopped at the entry, an incomplete one, a traced name that is itself
#     reflective and a site that is not this bytecode's are not trusted even with it;
#   - in a build that keeps the bytecode (BC2CPP_BYTECODE_KEPT=1), a reflective send in a method body is a note, traced or
#     not: a body left out still runs, interpreted. A traced site's names are roots without the opt-in, whatever the trace.
#
# Usage: ruby scripts/bc2cpp/world_dump_check.rb

require 'json'
require 'set'
require 'tmpdir'
require_relative 'check_support'
require_relative '../../tools/bc2cpp/registry'
require_relative '../../tools/bc2cpp/main_reachability'
require_relative '../../tools/bc2cpp/world_dump'

suite = FixtureCheck.new('world_dump_check')

def world(entry:, entered: [], classes: [], reached: true, layer: 'world', trace: nil, sites: nil)
  { 'format' => 1, 'kind' => 'mrbbc-world', 'layer' => layer, 'at' => entry && "Game##{entry}",
    'entry' => entry && { 'id' => 0, 'owner' => 'Game', 'name' => entry, 'singleton' => false },
    'entry_reached' => reached, 'entered' => entered.map { |n| { 'id' => 1, 'owner' => 'Game', 'name' => n, 'singleton' => false } },
    'classes' => classes, 'trace' => trace, 'reflective_sites' => sites }.compact
end

Dir.mktmpdir('world_dump_check') do |dir|
  write = lambda do |name, data|
    path = File.join(dir, name)
    File.write(path, JSON.generate(data))
    path
  end

  puts '-- reading a dump'
  classes = [{ 'name' => 'Game', 'methods' => [
    { 'name' => 'tick', 'body' => 'method', 'layer' => 'app' },
    { 'name' => 'on_key', 'body' => 'define_method', 'defined_as' => 'on_key', 'layer' => 'app' },
    { 'name' => 'speed', 'body' => 'attr', 'layer' => 'app' },
    { 'name' => 'step', 'body' => 'alias', 'body_name' => 'tick', 'layer' => 'app' },
    { 'name' => 'inspect', 'layer' => 'core' }
  ] }]
  w = WorldDump.read(write.call('w.json', world(entry: 'main_loop', entered: %w[setup], classes: classes)))
  roots = WorldDump.roots(w)
  suite.check("the roots are the entry, the boot's methods and the run-time names (#{roots.names.to_a.sort.join(' ')})",
              roots.names == Set['main_loop', 'setup', 'on_key', 'speed', 'step', 'tick'])
  suite.check('a lower layer gives no root', !roots.names.include?('inspect'))
  base = MainRoots::Result.new(names: Set['host_call'], functions: Set['main'], refusals: ['r'], native_paths: Set['/n.c'])
  joined = WorldDump.roots(w, base)
  suite.check('a manifest\'s roots join the dump\'s',
              joined.names.include?('host_call') && joined.names.include?('main_loop') && joined.functions == Set['main'] &&
              joined.refusals == ['r'] && joined.native_paths == Set['/n.c'])
  app = WorldDump.read(write.call('app.json', world(entry: 'main_loop', layer: 'app')))
  suite.check('the runtime\'s app layer reads as a dump', app.entry == 'main_loop' && app.sites == [] && app.trace.nil?)
  site = { 'owner' => 'Game', 'method' => 'tick', 'path' => '', 'pc' => 4, 'sym' => 'send', 'names' => ['a'], 'complete' => true }
  read_sites = WorldDump.read(write.call('sites.json', world(entry: 'main_loop', trace: 'exit', sites: [site])))
  suite.check('a dump\'s trace and reflective sites are read', read_sites.trace == 'exit' && read_sites.sites == [site])
  refused = lambda do |data|
    WorldDump.read(write.call('bad.json', data))
    false
  rescue RuntimeError
    true
  end
  suite.check('a file that is not a dump is refused', refused.call({ 'format' => 1 }))
  suite.check('a dump whose entry never ran is refused', refused.call(world(entry: 'main_loop', reached: false)))

  suite.require_mrbc!
  analyze = lambda do |source, roots, boot_world, kept: false|
    suite.compile(source) do |ireps, root|
      registry = build_registry(ireps, root).first
      keys = registry.values.flatten.select(&:irep).to_set { |d| "#{d.owner}##{d.name}" }
      MainReachability.analyze(ireps, registry, roots, prunable_keys: keys, seed_named: false, boot_world: boot_world,
                                                       bytecode_kept: kept)
    end
  end

  puts '-- a reflective send of the boot'
  boot = <<~RUBY
    class Game
      def main_loop; tick; end
      def tick; 1; end
      def unused; 2; end
      def setup; 3; end
    end
    Game.new.send(ARGV.fetch(0, 'setup').to_sym)
  RUBY
  dump = WorldDump.roots(WorldDump.read(write.call('boot.json', world(entry: 'main_loop', entered: %w[setup]))))
  with = analyze.call(boot, dump, true)
  suite.check("with the dump the send is a note (#{with.notes.join('; ')})",
              with.refusals.empty? && with.notes.any? { |n| n.include?('bounded by the world dump') })
  suite.check("the entry's callees and the boot's methods are kept, the rest pruned (#{with.dead_keys.to_a.sort.join(' ')})",
              with.dead_keys == Set['Game#unused'])
  without = analyze.call(boot, dump, false)
  suite.check('without it the send keeps every body', !without.refusals.empty? && without.dead_keys.empty?)

  puts '-- the bodies the pass may leave out (MainReachability.prunable_keys)'
  # As bc2cpp.rb runs it: every registered name a root (seed_named), the unregistered keys (none here) prunable.
  prunable = lambda do |kept|
    ENV['BC2CPP_BYTECODE_KEPT'] = kept
    suite.compile(boot) do |ireps, root|
      registry = build_registry(ireps, root).first
      MainReachability.analyze(ireps, registry, dump, prunable_keys: MainReachability.prunable_keys(Set.new, registry), boot_world: true)
    end
  ensure
    ENV.delete('BC2CPP_BYTECODE_KEPT')
  end
  suite.check('a registered body stays: its name is callable', prunable.call(nil).dead_keys.empty?)
  kept = prunable.call('1')
  suite.check("a build that keeps the bytecode (BC2CPP_BYTECODE_KEPT=1) prunes it (#{kept.dead_keys.to_a.sort.join(' ')})",
              kept.dead_keys == Set['Game#unused'] && !kept.labels.empty?)

  puts '-- a reflective send after the entry'
  late = <<~RUBY
    class Game
      def main_loop; send(ARGV.fetch(0, 'tick').to_sym); end
      def tick; 1; end
      def unused; 2; end
    end
  RUBY
  late_roots = WorldDump.roots(WorldDump.read(write.call('late.json', world(entry: 'main_loop'))))
  late_reach = analyze.call(late, late_roots, true)
  suite.check('a send in a method body still keeps every body', !late_reach.refusals.empty? && late_reach.dead_keys.empty?)
  late_kept = analyze.call(late, late_roots, true, kept: true)
  # ('tick', a string of main_loop, is a name it reaches: MainReachability.lookup_names)
  suite.check("with the bytecode kept it is a note, and the rest is left interpreted (#{late_kept.dead_keys.to_a.sort.join(' ')})",
              late_kept.refusals.empty? && late_kept.notes.any? { |n| n.include?('bytecode kept') } &&
              late_kept.dead_keys == Set['Game#unused'])

  puts '-- a traced reflective send in a method body'
  traced = <<~RUBY
    class Game
      def main_loop; handle(ARGV.fetch(0, 'up')); each_key; end
      def handle(key); send("on_\#{key}"); end
      def each_key; %w[up down].each { |k| __send__(:"on_\#{k}") }; end
      def on_up; 1; end
      def on_down; 2; end
      def on_left; 3; end
    end
  RUBY
  # The sites as the dump's run writes them (tests/mrbbc/world_dump/run.sh checks the runtime's side): the body, the path from
  # its irep and the send's address, read off this compile's bytecode.
  site_of = lambda do |ireps, registry, method, path, sym|
    body = registry.values.flatten.find { |d| d.owner.to_s == 'Game' && d.name.to_s == method && d.irep }
    irep = ireps.fetch(body.irep)
    path.split('.').each { |i| irep = ireps.fetch(irep.reps[i.to_i]) }
    insn = irep.instructions.find { |i| BytecodeIR::Ops::SEND.include?(i.op) && i.sym.to_s == sym }
    { 'id' => 1, 'owner' => 'Game', 'method' => method, 'singleton' => false, 'path' => path, 'pc' => insn.addr, 'sym' => sym,
      'calls' => 3, 'complete' => true }
  end
  run = lambda do |trust, trace: 'exit', handle: {}, each_key: {}, kept: false|
    suite.compile(traced) do |ireps, root|
      registry = build_registry(ireps, root).first
      sites = [site_of.call(ireps, registry, 'handle', '', 'send').merge('names' => %w[on_up on_down]).merge(handle),
               site_of.call(ireps, registry, 'each_key', '0', '__send__').merge('names' => %w[on_up on_down]).merge(each_key)]
      w = WorldDump.read(write.call('traced.json', world(entry: 'main_loop', trace: trace, sites: sites)))
      keys = registry.values.flatten.select(&:irep).to_set { |d| "#{d.owner}##{d.name}" }
      MainReachability.analyze(ireps, registry, WorldDump.roots(w), prunable_keys: keys, seed_named: false, boot_world: w,
                                                                    trust_trace: trust, bytecode_kept: kept)
    end
  end
  trusted = run.call(true)
  suite.check("trusted, the traced sites are notes (#{trusted.refusals.join('; ')})",
              trusted.refusals.empty? && trusted.notes.count { |n| n.include?('trusted under BC2CPP_WORLD_TRUST_TRACE=1') } == 2)
  suite.check("trusted, what the traced names do not reach is pruned (#{trusted.dead_keys.to_a.sort.join(' ')})",
              trusted.dead_keys == Set['Game#on_left'])
  untrusted = run.call(false)
  suite.check('without the opt-in the traced send keeps every body',
              !untrusted.refusals.empty? && untrusted.dead_keys.empty? &&
              untrusted.refusals.all? { |r| r.include?('BC2CPP_WORLD_TRUST_TRACE=1 would take them') })
  suite.check("without it the result reports what trusting would prune (#{untrusted.would_prune.to_a.sort.join(' ')})",
              untrusted.would_prune == Set['Game#on_left'])
  ENV['BC2CPP_WORLD_TRUST_TRACE'] = '1'
  suite.check('the opt-in is BC2CPP_WORLD_TRUST_TRACE=1', run.call(nil).dead_keys == Set['Game#on_left'])
  ENV.delete('BC2CPP_WORLD_TRUST_TRACE')
  suite.check('and off by default', run.call(nil).dead_keys.empty?)
  untraced = run.call(true, each_key: { 'pc' => -1 })
  suite.check('a site not in this bytecode (another address) is not bounded',
              untraced.dead_keys.empty? && untraced.refusals.any? { |r| !r.include?('traced') })
  suite.check('nor one of another name', run.call(true, handle: { 'sym' => 'public_send' }).dead_keys.empty?)
  boot_only = run.call(true, trace: 'entry')
  suite.check('a trace that stopped at the entry is not trusted',
              boot_only.dead_keys.empty? && boot_only.would_prune.empty? &&
              boot_only.refusals.any? { |r| r.include?('--until exit') })
  suite.check('nor an incomplete one', run.call(true, handle: { 'complete' => false }).dead_keys.empty?)
  suite.check('nor one that called a reflective name',
              run.call(true, handle: { 'names' => %w[on_up send] }).refusals.any? { |r| r.include?('reflective send') })
  more = run.call(true, handle: { 'names' => %w[on_up on_left] })
  suite.check("a traced name is a root (#{more.dead_keys.to_a.sort.join(' ')})", more.dead_keys.empty? && more.refusals.empty?)

  puts '-- the trace in a build that keeps the bytecode (BC2CPP_BYTECODE_KEPT=1)'
  # A body left out still runs, interpreted: no opt-in, and a trace that stopped at the entry still says what to compile.
  kept = run.call(false, trace: 'entry', kept: true)
  suite.check("without the opt-in the traced names are roots and the rest is pruned (#{kept.dead_keys.to_a.sort.join(' ')})",
              kept.refusals.empty? && kept.dead_keys == Set['Game#on_left'] &&
              kept.notes.count { |n| n.include?("the world dump's trace compiles on_up on_down") } == 2)
  kept_wide = run.call(false, kept: true, handle: { 'names' => %w[on_up on_left] }, each_key: { 'names' => %w[on_up] })
  suite.check("each traced name is a root (#{kept_wide.dead_keys.to_a.sort.join(' ')})",
              kept_wide.refusals.empty? && kept_wide.dead_keys == Set['Game#on_down'])
  kept_untraced = run.call(false, kept: true, handle: { 'pc' => -1 }, each_key: { 'pc' => -1 })
  suite.check("an untraced site is a note too, and what it may call stays interpreted (#{kept_untraced.dead_keys.to_a.sort.join(' ')})",
              kept_untraced.refusals.empty? && kept_untraced.dead_keys == Set['Game#on_up', 'Game#on_down', 'Game#on_left'])
end

suite.finish!
