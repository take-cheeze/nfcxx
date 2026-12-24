# A WeakRef answers the methods of the object it refers to (CRuby's is a Delegator): ActiveRecord's pool reaper asks its pools so
require 'weakref'
class Pool
  def initialize = @d = false
  def discarded? = @d
  def reap(x, y: 1) = [x, y]
  def each_one = yield(1)
end
# (forwarded where a call no method answers reaches the runtime: in a program with a method_missing)
class Other
  def nope = 1
  def method_missing(name, *args) = name == :gone ? args : super
  def respond_to_missing?(name, all = false) = name == :gone || super
end
p Other.new.nope, Other.new.gone(2)
pool = Pool.new
w = WeakRef.new(pool)
p w.weakref_alive?, w.discarded?, w.reap(3), w.reap(3, y: 4), w.each_one { |x| x + 1 }
refs = [w]
refs.select! do |q|
  q.weakref_alive? && !q.discarded?
rescue WeakRef::RefError
end
p refs.size, w.class, w.__getobj__.equal?(pool)
begin
  w.nope
rescue NoMethodError => e
  p e.class
end
p w.respond_to?(:discarded?), w.respond_to?(:zork), w.respond_to?(:weakref_alive?)
