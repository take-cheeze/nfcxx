# frozen_string_literal: true

require_relative 'ivar_slot_assured'

# CodeGen: UNSET_NIL. An embedded mrb_value slot that starts as undef is read `mrb_undef_p(f) ? nil : f`. undef and
# nil differ only to the code that asks whether an ivar is defined; when nothing in the world can ask, the slots start
# as nil and every read is the bare field. The askers (3rd/mruby src/variable.c) are mrb_iv_foreach
# (instance_variables, Marshal.dump), mrb_obj_iv_defined (instance_variable_defined?, `defined?(@x)`, which compiles
# to that send) and mrb_iv_remove (remove_instance_variable). Kernel#inspect lists the ivars of an MRB_TT_OBJECT only,
# and an embedding instance is CDATA; dup and clone copy the payload bytes. The decision is one per world, so every
# bc2cpp run of a build (each gem, each shard) allocates and reads the slots alike.
class CodeGen
  # The Ruby names that reach the askers: a world naming one keeps undef.
  UNSET_NIL_RUBY_ASKERS = %w[instance_variables instance_variable_defined? remove_instance_variable].freeze
  # A scanned native spelling one of these may ask. Each audited native below asks only as its entry says.
  UNSET_NIL_NATIVE_TOKENS = %w[mrb_iv_foreach mrb_iv_defined mrb_obj_iv_defined mrb_iv_remove mrb_obj_instance_variables
                               instance_variables instance_variable_defined remove_instance_variable].freeze
  # Path suffix => the world names it needs unnamed (nil: none, it never asks about an embedding instance).
  UNSET_NIL_AUDITED_NATIVES = {
    # The askers themselves, reached by the Ruby names above.
    'src/variable.c' => nil, 'mruby-metaprog/src/metaprog.c' => nil,
    # inspect: MRB_TT_OBJECT only; remove_instance_variable: by name.
    'src/kernel.c' => nil,
    # init_copy copies a CDATA payload with memcpy; the rest asks classes and modules.
    'src/class.c' => nil, 'src/rom_graph.c' => nil,
    # A Hash's own ifnone; a Binding's or Method's own ivars.
    'src/hash.c' => nil, 'mruby-binding/src/binding.c' => nil, 'mruby-method/src/method.c' => nil,
    # Marshal.dump funcalls instance_variables on each object it writes.
    'mruby-marshal/src/marshal.cpp' => %w[dump]
  }.freeze

  # Do the embedded mrb_value slots of this world start as nil?
  def unset_nil?
    return @unset_nil if defined?(@unset_nil)

    reason = unset_nil_refusal
    warn "bc2cpp: unset-nil: #{reason || 'on'}" if ENV['BC2CPP_SLOT_ASSURED_REPORT'] == '1'
    @unset_nil = reason.nil?
  end

  # Why some code may ask whether an embedded ivar is defined, or nil.
  def unset_nil_refusal
    return 'BC2CPP_UNSET_NIL=0' if ENV['BC2CPP_UNSET_NIL'] == '0'
    return 'no closed world' if @closed_world.nil? || @outside_ivar_names.nil?
    return "global refusal #{@closed_world.global_refusal}" if @closed_world.global_refusal

    named = UNSET_NIL_RUBY_ASKERS.find { |name| slot_world_names?(name) }
    return "#{named} is named" if named
    # eval'd source could name an asker.
    reason = slot_eval_call
    return reason if reason

    @closed_world.native_token_files.each do |path, tokens|
      spelled = UNSET_NIL_NATIVE_TOKENS.select { |token| tokens.include?(token) }
      next if spelled.empty?

      audited = UNSET_NIL_AUDITED_NATIVES.find { |suffix, _| path.end_with?("/#{suffix}") || path == suffix }
      return "#{path} spells #{spelled.join(' ')}" unless audited

      named = Array(audited.last).find { |name| slot_world_names?(name) }
      return "#{path} asks through #{named}, which is named" if named
    end
    nil
  end
end
