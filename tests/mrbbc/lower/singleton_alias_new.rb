# singleton_class.send :alias_method, :private_new, :new and private_class_method :new (concurrent-ruby's Condition): the alias
# runs Class#new on the class (`private_class_method :new` is accepted; a call of `new` with a receiver is not refused)
class Cond
  singleton_class.send :alias_method, :private_new, :new
  private_class_method :new
  def initialize(lock, extra = 0)
    @lock = lock
    @extra = extra
  end
  def self.build(lock) = private_new(lock, 5)
  def info = [@lock, @extra]
end
[Cond.build(:l).info, Cond.private_new(:m).info]
