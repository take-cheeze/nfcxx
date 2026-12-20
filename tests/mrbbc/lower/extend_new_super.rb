# an extended module's `new` that calls super(*args, &block) (concurrent-ruby's SafeInitialization): the class's own new runs
# with the arguments, in a subclass too
module Safe
  def new(*args, &block)
    super(*args, &block)
  ensure
    $barrier = ($barrier || 0) + 1
  end
end
class Impl
  extend Safe
  def initialize(value = nil, other = 0)
    @value = value
    @other = other
  end
  def info = [@value, @other]
end
class Ref < Impl; end
class Other
  def self.new(*args, &block) = [:other, args.size]
end
l = lambda { |level, name = nil| }
[Impl.new(1).info.first(2), Impl.new.info.first(2), Ref.new(2, 3).info.first(2), Impl.new(l).info.first(2).size, $barrier, Other.new(1)]
