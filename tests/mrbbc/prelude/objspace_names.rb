require "objspace"
module ObjectSpace
  class << self
    private :_dump
  end
end
p ObjectSpace.respond_to?(:_dump), ObjectSpace.respond_to?(:trace_object_allocations)
class Own
  def memsize_of(x) = x
end
p Own.new.memsize_of(3)
