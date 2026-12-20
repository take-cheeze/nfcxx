# A send on `Scope::Name` of a constant the program never defines (an autoloaded one of a closed world; error_reporter.rb's
# set_context calls ActiveSupport::ExecutionContext.set(...)): the constant lookup raises NameError when it runs.
module Scope
  class Rep
    def set_context(...)
      Scope::Missing.set(...)
    end
  end
end
Scope::Rep.new.set_context(a: 1) { :b }
