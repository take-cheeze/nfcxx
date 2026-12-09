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
#   - a reflective send in a method body still keeps every body.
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

def world(entry:, entered: [], classes: [], reached: true, layer: 'world')
  { 'format' => 1, 'kind' => 'mrbbc-world', 'layer' => layer, 'at' => entry && "Game##{entry}",
    'entry' => entry && { 'id' => 0, 'owner' => 'Game', 'name' => entry, 'singleton' => false },
    'entry_reached' => reached, 'entered' => entered.map { |n| { 'id' => 1, 'owner' => 'Game', 'name' => n, 'singleton' => false } },
    'classes' => classes }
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
  suite.check('the runtime\'s app layer reads as a dump', app.entry == 'main_loop')
  refused = lambda do |data|
    WorldDump.read(write.call('bad.json', data))
    false
  rescue RuntimeError
    true
  end
  suite.check('a file that is not a dump is refused', refused.call({ 'format' => 1 }))
  suite.check('a dump whose entry never ran is refused', refused.call(world(entry: 'main_loop', reached: false)))

  suite.require_mrbc!
  analyze = lambda do |source, roots, boot_world|
    suite.compile(source) do |ireps, root|
      registry = build_registry(ireps, root).first
      keys = registry.values.flatten.select(&:irep).to_set { |d| "#{d.owner}##{d.name}" }
      MainReachability.analyze(ireps, registry, roots, prunable_keys: keys, seed_named: false, boot_world: boot_world)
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
  late_reach = analyze.call(late, WorldDump.roots(WorldDump.read(write.call('late.json', world(entry: 'main_loop')))), true)
  suite.check('a send in a method body still keeps every body', !late_reach.refusals.empty? && late_reach.dead_keys.empty?)
end

suite.finish!
