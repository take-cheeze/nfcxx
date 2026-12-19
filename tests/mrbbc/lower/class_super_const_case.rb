# a class whose superclass is a constant bound by a `case` (concurrent-ruby's AtomicReferenceImplementation): the subclass's
# new reaches the superclass's initialize with its arguments
class Impl
  def initialize(value = nil)
    @value = value
  end
  def get = @value
end
Choice = case
         when false then Object
         else Impl
         end
class Ref < Choice
  def to_s = "ref"
end
[Ref.new(2).get, Ref.new.get, Ref.superclass == Impl]
