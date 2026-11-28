# frozen_string_literal: true

require 'digest'
require_relative 'call_facts'
require_relative 'runtime_header'

# PROGRAM_CLASS_SLOTS (BC2CPP_PROGRAM_CLASS_SLOTS=0 turns it off): one OWNER_CLASS_CACHE table for the program
# instead of one per compiled gem. An owner's slot is its rank in the universe: every owner the registry (core
# hidden definitions too), the superclass table, the closed world's class and module declarations and the core
# hierarchy (CORE_SELF_NATIVE's definers) name, sorted. All of them are built before
# SHARED_GENERATION forks from the same input for every gem, so each gem numbers an owner alike, and a helper that
# tests owner classes prints the same text in every gem (CROSS_GEM_SHARE keeps one copy). An owner outside the
# universe takes a slot after it, in a table of the gem's own.
#
# The table and its VM live in a header named by the digest of the universe and of the lookup the slots are filled
# by, at file scope, so gems that disagree on either get different tables, never one table read two ways
# (runtime_header_check.rb's --isolation fails when the gems of a build include different ones). A slot holds what the
# gem's own slot held: the lookup, the uncached miss (nullptr), the VM binding and the reset at gem_init/gem_final are
# the same code, and a reset by any gem clears every slot, which only costs a refill.
#
# ROM_CLASS_CELLS (BC2CPP_ROM_CLASS_CELLS=1, a build that links a ROM class graph): a slot is a cell the link
# chooses instead of a RAM array. The header only declares the cell table, a reset and a claim; the program's link
# defines them from the owners file written beside the header (one constant path per line, in slot order) and the
# graph it links (rpg-maker-clone's scripts/wio/rom_graph_cells.rb). An owner the graph holds gets a const cell with
# its ROM class, any other a RAM cell filled by the same lookup.
module ProgramClassSlots
  ENV_KEY = 'BC2CPP_PROGRAM_CLASS_SLOTS'
  CELLS_KEY = 'BC2CPP_ROM_CLASS_CELLS'
  # Bumped when the header's layout changes.
  FORMAT = 1
  # A constant path, as the slot's lookup spells it in C++ strings; any other owner keeps a slot of the gem's own.
  OWNER = /\A[A-Z]\w*(?:::[A-Z]\w*)*(?:\.singleton)?\z/

  module_function

  def enabled?(env = ENV)
    env[ENV_KEY] != '0' && !env[RuntimeHeader::DIR_KEY].to_s.empty?
  end

  # The sorted owner universe, or nil when the program-wide table is off.
  def universe(known_owners, superclass_of, closed_world = nil)
    return nil unless enabled?

    owners = known_owners.to_a + superclass_of.keys + superclass_of.values.grep(String) + CallFacts::CORE_SUPER.keys
    owners += closed_world.declared_class_names + closed_world.declared_module_names.to_a + closed_world.declared_superclass_names if closed_world
    owners.map(&:to_s).grep(OWNER).uniq.sort.freeze
  end

  def cells?(env = ENV)
    env[CELLS_KEY] == '1'
  end

  def digest(universe, lookup)
    Digest::SHA256.hexdigest([FORMAT, lookup, *(cells? ? ['cells'] : []), *universe].join("\n"))[0, 16]
  end

  def state_name(digest) = "bc2cpp_pw_class_state_#{digest}"
  def slots_name(digest) = "bc2cpp_pw_class_slots_#{digest}"
  def cells_name(digest) = "bc2cpp_pw_class_cells_#{digest}"
  def reset_name(digest) = "bc2cpp_pw_class_reset_#{digest}"
  def claim_name(digest) = "bc2cpp_pw_class_claim_#{digest}"

  # The constant path a slot's lookup resolves (CodeGen#lexical_scope_path's).
  def owner_path(owner) = owner.sub(/\.singleton\z/, '')

  # Writes the header for `universe` and returns the line that includes it.
  def include_line(universe, lookup)
    d = digest(universe, lookup)
    path = File.join(ENV.fetch(RuntimeHeader::DIR_KEY), "bc2cpp_pw_classes_#{d}.hxx")
    return [d, cells_header(path, d, universe)] if cells?

    RuntimeHeader.write_once(path, <<~CPP)
      #pragma once
      // PROGRAM_CLASS_SLOTS (program_class_slots.rb): the owner-class slots of every compiled gem, one per program.
      struct mrb_state;
      struct RClass;
      inline mrb_state* #{state_name(d)} = nullptr;
      inline struct RClass* #{slots_name(d)}[#{[universe.size, 1].max}] = {};
    CPP
    [d, "#include \"#{path}\"\n"]
  end

  # ROM_CLASS_CELLS: the declarations, and the owners file the link reads (written first, so a header never names a
  # table no owners file describes).
  def cells_header(path, d, universe)
    RuntimeHeader.write_once(path.sub(/\.hxx\z/, '.owners'), universe.map { |owner| "#{owner_path(owner)}\n" }.join)
    RuntimeHeader.write_once(path, <<~CPP)
      #pragma once
      // PROGRAM_CLASS_SLOTS, ROM_CLASS_CELLS (program_class_slots.rb): the link defines the cells.
      struct mrb_state;
      struct RClass;
      inline mrb_state* #{state_name(d)} = nullptr;
      extern "C" struct RClass** const #{cells_name(d)}[#{[universe.size, 1].max}];
      extern "C" void #{reset_name(d)}(void);
      extern "C" void #{claim_name(d)}(mrb_state*);
    CPP
    "#include \"#{path}\"\n"
  end
end
