# frozen_string_literal: true

require_relative 'native_core_result_sigs'

# NATIVE_RESULT_FACTS: what a call that returns from an RGSS native hands back, per exact
# receiver class. A fact pins the registration's callee text and the delegation chain down to the
# function whose `return`s decide the kind; rpg-maker-clone scripts/bc2cpp-rpg/native_result_facts_check.rb re-audits both.
# The kind of each fact is declared in sig/bc2cpp/declarations.rbs#rgss_results, not here (see NativeResultFacts.kind).
# Kinds: :fixnum (mrb_fixnum_value), :float (mrb_float_value), a class name (mrb_obj_new of that constant).
# SELF_RESULTS: a fact whose every return is `self` has its owner as kind (no declaration): a fact is used only for a
# receiver proven exactly that owner, and for a name's native join only while no subclass of the owner exists.
# BC2CPP_NATIVE_SELF_RESULTS=0 drops them.
# Left out on purpose, as not one class on every path: Viewport#rect/#ox/#oy (an unset ivar reads nil),
# Window/Plane readers, and the other setters and drawing calls (no bytecode reads what they return).
module NativeResultFacts
  Fact = Struct.new(:callee, :chain, :self_result)

  def self.accessor(function, chain = [function])
    Fact.new(function, chain)
  end

  def self.self_result(function)
    Fact.new(function, [function], true)
  end

  def self.component(owner, field)
    Fact.new("component_get<#{owner}, &#{owner}::#{field}>", ['component_get'])
  end

  FACTS = {
    'RGSS::Bitmap' => {
      'width' => accessor('bmp_width'),
      'height' => accessor('bmp_height'),
      'rect' => accessor('bmp_rect'),
      'text_size' => accessor('bmp_text_size', %w[bmp_text_size bmp_text_size_native_body bmp_text_size_body])
    },
    'RGSS::Rect' => {
      'x' => accessor('rect_x', %w[rect_x rect_x_direct]),
      'y' => accessor('rect_y', %w[rect_y rect_y_direct]),
      'width' => accessor('rect_width', %w[rect_width rect_width_direct]),
      'height' => accessor('rect_height', %w[rect_height rect_height_direct]),
      'set' => self_result('rect_set')
    },
    'RGSS::Color' => {
      'red' => component('Color', 'red'),
      'green' => component('Color', 'green'),
      'blue' => component('Color', 'blue'),
      'alpha' => component('Color', 'alpha')
    },
    'RGSS::Tone' => {
      'red' => component('Tone', 'red'),
      'green' => component('Tone', 'green'),
      'blue' => component('Tone', 'blue'),
      'gray' => component('Tone', 'gray')
    }
  }.freeze

  KINDS = NativeCoreResultSigs.load_kinds(NativeCoreResultSigs::RGSS_PATH, scalars: true, classes: %w[RGSS::Rect]).freeze
  DECLARED_FACTS = FACTS.transform_values { |names| names.reject { |_name, fact| fact.self_result } }.freeze
  # The kinds and the declared facts describe the same (owner, name) pairs; a mismatch is a broken table, not a silent gap.
  unless KINDS.transform_values(&:keys).values.flatten.sort == DECLARED_FACTS.transform_values(&:keys).values.flatten.sort &&
         KINDS.keys.sort == FACTS.keys.sort
    raise 'bc2cpp: sig/bc2cpp/declarations.rbs#rgss_results and NATIVE_RESULT_FACTS name different (owner, method) pairs'
  end

  module_function

  # :fixnum, :float, a class name, or nil when nothing is declared for `name` on `owner`.
  def kind(name, owner)
    return owner if self_result?(name, owner)

    KINDS.dig(owner, name)
  end

  # SELF_RESULTS: `name` on `owner` returns its receiver.
  def self_result?(name, owner)
    ENV['BC2CPP_NATIVE_SELF_RESULTS'] != '0' && FACTS.dig(owner, name)&.self_result == true
  end
end
