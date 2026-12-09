# frozen_string_literal: true

require 'json'
require 'set'
require_relative 'main_roots'

# BC2CPP_WORLD_DUMP (docs/notes/mrbbc-world-dump.md): the world a program's boot left, as scripts/mrbbc-world-dump.rb writes
# it (world.json, or the runtime's app.json), taken when the entry method started. It stands for the host the program is
# compiled for: the host boots the program and then calls the entry. So it gives the roots of the main-root reachability
# (MainReachability) as a host AST manifest does (BC2CPP_MAIN_AST, which it may join):
#   - the entry's name: what the host calls;
#   - the names of the methods the boot ran: a reflective send of the boot (send, public_send, ...) reached them;
#   - the names define_method, a run-time attr_* or alias_method gave a body during the boot, which no literal of the
#     program's bytecode need spell.
# And it bounds the reflection of the boot itself: a reflective site of the top-level code or of a class body (code no method
# body holds, which runs during the boot) did what the dump shows, so it does not make the pass keep every body (a
# MainReachability note, not a refusal). A site in a method body may run after the entry, with names the boot never saw: it
# still refuses. The dump describes the boot as it ran: a boot whose classes or methods depend on its input (ARGV, ENV, files)
# needs a dump taken with that input.
module WorldDump
  World = Struct.new(:path, :entry, :entered, :defined, keyword_init: true)

  module_function

  def read(path)
    data = JSON.parse(File.read(path))
    unless data['kind'] == 'mrbbc-world' && data['format'] == 1 && %w[app world].include?(data['layer'])
      raise "BC2CPP_WORLD_DUMP: #{path} is not a world dump (scripts/mrbbc-world-dump.rb writes world.json)"
    end
    unless data['entry_reached']
      raise "BC2CPP_WORLD_DUMP: #{path}: the entry #{data['at']} was never called; take the dump again with an entry the " \
            'program calls'
    end

    defined = Set.new
    data.fetch('classes').each do |c|
      %w[methods singleton_methods].each do |list|
        c.fetch(list, []).each do |m|
          next unless %w[app].include?(m.fetch('layer', 'app'))
          next unless %w[define_method attr alias].include?(m['body']) || m['body_name']

          defined << m.fetch('name')
          defined << m['body_name'] if m['body_name']
          defined << m['defined_as'] if m['defined_as']
        end
      end
    end
    World.new(path: path, entry: data['entry'] && data['entry']['name'],
              entered: data.fetch('entered', []).filter_map { |m| m['name'] }.to_set, defined: defined)
  end

  # The roots of MainReachability: those of the dump, joined to base (a MainRoots::Result, or nil for none).
  def roots(world, base = nil)
    names = (base ? base.names.dup : Set.new)
    names << world.entry if world.entry
    names.merge(world.entered)
    names.merge(world.defined)
    MainRoots::Result.new(names: names, functions: base ? base.functions : Set.new, refusals: base ? base.refusals : [],
                          native_paths: base ? base.native_paths : Set.new)
  end
end
