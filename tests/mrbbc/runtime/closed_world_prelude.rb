# frozen_string_literal: true

# The closed world's Ruby prelude: the methods of CRuby's core that a closed program (every source compiled in) answers in
# Ruby. It is compiled FIRST (scripts/mrbbc-gem-sources.rb puts it at the head of the source list; --no-prelude leaves it
# out), so a program's own method of the same name can `super` into it (the lowering's native handling of these names does
# not give `super` a method to reach), and so a builtin that is only ever a Ruby one-liner need not be written in C.
# CRuby itself must NOT load this file: its own core has the real methods (scripts/mrbbc-eval-units.rb discover without
# --interp skips it).

class Module
  # nothing is left to load: every source is compiled in, and `require` is a no-op, so an autoload never has a file to
  # fetch. ActiveSupport::Autoload#autoload calls `super` into this one.
  def autoload(_name, _path) = nil

  def autoload?(_name, _inherit = true) = nil
end

class Object
  # Kernel#autoload (a plain `autoload :A, 'a'` at the top level or in a method) is private
  private def autoload(_name, _path) = nil

  private def autoload?(_name, _inherit = true) = nil
end
