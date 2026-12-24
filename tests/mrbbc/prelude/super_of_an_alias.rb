class A; def f() = 1; end
class B < A
  def f() = [super]
  def blk() = [1].map { f2(super()) } rescue 0
end
class A; def blk() = 2; def f2(x) = x; end
class C < B; alias g f; alias blk2 blk; def h() = g; end
p C.new.g, C.new.h, C.new.blk2
module M; def f() = [:m, super]; end
class D < A; include M; alias g f; end
p D.new.g
class E < A; def f() = [:e, super]; end
class E; alias old f; def f() = [:new, old]; end
p E.new.f
# an operator's alias, whose super is in a block that holds a lock (concurrent-ruby's Map#put)
class Store
  def []=(key, value)
    (@h ||= {})[key] = value
  end
end
class LockedStore < Store
  def initialize = @lock = Mutex.new
  def []=(key, value)
    @lock.synchronize { super }
  end
end
class PutStore < LockedStore
  alias_method :put, :[]=
  def use(key, value) = put(key, value)
  attr_reader :h
end
store = PutStore.new
store.put(1, 2)
store.use(3, 4)
p store.h
# an alias in a singleton class
class Parent; def self.make(x) = [:parent, x]; end
class Child < Parent
  def self.make(x) = [:child, super]
end
class Grandchild < Child
  class << self
    alias build make
  end
end
p Grandchild.build(1), Child.make(2)
