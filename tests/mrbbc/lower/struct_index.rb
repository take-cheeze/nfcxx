# Struct#[] and []= by a name (a Symbol or a String, computed too) and by an offset, and Proc#yield
P = Struct.new(:x, :y)
class Q < P
  def sum = self[:x] + self["y"]
end

def err
  yield
rescue NameError, IndexError, TypeError, FrozenError => e
  [e.class, e.class == FrozenError ? nil : e.message]
end

q = Q.new(1, 2)
n = "xy"[1]
q[n] = 5
q[0] = 7
two = proc { |a, b| [a, b] }
[q[n], q["x"], q[:y], q[-1], q[0], q.sum, q.to_a, err { q["z" + ""] }, err { q[:z] = 1 }, err { q[4] }, err { q[-3] = 0 },
 err { q[nil] }, err { q.freeze[:x] = 1 }, two.yield(1), two.yield(1, 2), two.yield([3, 4]), ->(x) { x * 2 }.yield(4)]
