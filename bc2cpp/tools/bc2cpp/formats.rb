# frozen_string_literal: true

# The inputs bc2cpp takes, for both of its entry points: backend.rb requires this file, and native_build.rb puts its text
# before native_main.rb's (the native entry is one compiled source).
module Bc2cppFormats
  # the C++ build's environment settings, which the mrbbc backend refuses when one is set
  CPP_INPUTS = %w[BC2CPP_BUILD_GEMS NATIVE_SRCS FOREIGN_RUBY_SRCS BC2CPP_LINKED_NATIVE_SRCS BC2CPP_LINKED_RUBY_SRCS
                  ONLY_OWNERS OTHER_OWNERS BC2CPP_TYPE_FACTS].freeze
  # --input's formats and the filename extension of each
  FORMATS = {
    'ruby' => '.rb', 'rite' => '.mrb', 'lua54' => '.luac', 'squirrel' => '.cnut',
    'mpy' => '.mpy', 'quickjs' => '.qjsbc', 'yarv' => '.yarb'
  }.freeze
  # the lowerer executable of each slot bytecode format (scripts/setup-slot-bytecode.sh builds them)
  LOWERERS = {
    'lua54' => 'lua54_lower', 'squirrel' => 'sq_lower',
    'mpy' => 'mpy_lower', 'quickjs' => 'qjs_lower', 'yarv' => 'yarvbc_lower'
  }.freeze
end
