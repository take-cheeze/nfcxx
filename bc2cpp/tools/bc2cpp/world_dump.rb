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
#
# The reflective sites (reflective_sites; the dump's run traces them, mrbbc_lower --trace-reflection): the names each call of
# TRACED_REFLECTION in a method body was called with during the run, through its end when "trace" is "exit"
# (mrbbc-world-dump.rb --until exit). A trace is evidence, not a proof: another run (other input, another path through the
# game) can call a site with a name this one never did. So a traced site is taken as calling only its traced names under
# BC2CPP_WORLD_TRUST_TRACE=1 alone (trust_trace?), and only when (trusted_site?): the trace covered the run after the entry
# ("exit"), the site's trace is complete (no name that is no Symbol or String, not more names than the runtime keeps), and
# no traced name is itself reflective (send(:send, x) dispatches again, untraced). Without it the site keeps every body as
# before, and the report says what trusting the trace would prune (MainReachability::Result#would_prune).
module WorldDump
  World = Struct.new(:path, :entry, :entered, :defined, :trace, :sites, keyword_init: true)
  # The calls the dump's run traces (mrb_lower.cpp's kTracedReflection, the same list): a name argument picks the method.
  TRACED_REFLECTION = %w[send __send__ public_send method public_method singleton_method instance_method
                         public_instance_method respond_to?].to_set.freeze
  TRUST_ENV = 'BC2CPP_WORLD_TRUST_TRACE'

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
              entered: data.fetch('entered', []).filter_map { |m| m['name'] }.to_set, defined: defined,
              trace: data['trace'], sites: data.fetch('reflective_sites', []))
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

  def trust_trace?
    ENV[TRUST_ENV] == '1'
  end

  # The traced sites of world found in this compile's bytecode: [irep label, send address] => site. A site is its body (owner,
  # method name, singleton or not), the path of child indices from the body's irep and the send's address there, and the
  # send's name: each must match (the dump's bytecode and this one are the same compiler's), else the site is not found and
  # the send it would have named stays unbounded. A site whose body is ambiguous (two definitions it may be) is dropped too.
  def sites(world, ireps, definitions)
    return {} unless world&.sites

    found = {}
    bodies = Hash.new { |h, k| h[k] = Set.new }
    definitions.values.flatten.each { |d| bodies[[d.owner.to_s, d.name.to_s]] << d.irep if d.irep }
    world.sites.each do |site|
      next unless site['owner'] && site['method']

      owner = site['singleton'] ? "#{site['owner']}.singleton" : site['owner']
      hits = bodies[[owner, site['method']]].filter_map { |label| locate(ireps, label, site) }.uniq
      found[hits.first] = site if hits.size == 1
    end
    found
  end

  def locate(ireps, label, site)
    irep = ireps[label]
    site.fetch('path').to_s.split('.').each do |index|
      child = irep && index.match?(/\A\d+\z/) ? irep.reps[index.to_i] : nil
      irep = child && ireps[child]
    end
    return nil unless irep

    insn = irep.instructions.find { |i| i.addr == site['pc'] }
    return nil unless insn && BytecodeIR::Ops::SEND.include?(insn.op) && insn.sym.to_s == site['sym']

    [irep.label, insn.addr]
  end

  # A traced site whose names may stand for every name it calls (see the module comment), or the reason it may not.
  def untrusted_reason(world, site)
    return "the trace stopped at the entry (take the dump with --until exit)" unless world.trace == 'exit'
    return 'its trace is incomplete' unless site['complete']

    reflective = site.fetch('names') & MainRoots::REFLECTION.to_a
    "it was called with the reflective #{reflective.join(', ')}" unless reflective.empty?
  end
end
