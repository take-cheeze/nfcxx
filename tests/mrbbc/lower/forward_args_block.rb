# def set_context(...) = Recv.set(...): forwards the keywords and the block to a singleton method of a module
# defined in a `class << self` body (error_reporter.rb's set_context to ActiveSupport::ExecutionContext.set)
module Ctx
  class << self
    def set(**options)
      r = [options.keys, block_given?]
      r << yield if block_given?
      r
    end
  end
end
class Reporter
  def set_context(...)
    Ctx.set(...)
  end
end
r = Reporter.new
[r.set_context(a: 1, b: 2), r.set_context(c: 3) { :blk }]
