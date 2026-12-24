# GC.stat(key), and a WeakRef's own methods beside a program's __getobj__.
require 'weakref'
a = GC.stat(:total_allocated_objects)
x = Array.new(10) { "a" + _1.to_s }
b = GC.stat(:total_allocated_objects)
p x.size, b >= a + 10, GC.stat.key?(:total_allocated_objects), GC.stat[:count] <= GC.stat(:count)
begin
  GC.stat(:nope)
rescue ArgumentError => e
  p e.message
end
class Boxed
  def __getobj__ = 7
end
def get(r) = r.__getobj__
k = [:gc, "x"]
r = WeakRef.new(k)
p r.weakref_alive?, r.__getobj__, get(r), get(Boxed.new)
p [r].filter_map { |q| q.__getobj__ if q.weakref_alive? }
p get([k].map { |o| WeakRef.new(o) }.first).equal?(k)
