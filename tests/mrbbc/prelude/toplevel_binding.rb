# frozen_string_literal: true

# TOPLEVEL_BINDING as a value (ERB#result dups it), and Encoding#dummy?
class Template
  def top = TOPLEVEL_BINDING.dup
end
p TOPLEVEL_BINDING.class, Template.new.top.class, Template.new.top.equal?(TOPLEVEL_BINDING)
p Encoding::UTF_8.dummy?, "a".encoding.dummy?, Encoding::BINARY.dummy?
