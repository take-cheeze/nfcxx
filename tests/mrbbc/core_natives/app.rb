# A native method of a name CORE_FIRST answers (tests/bc2cpp/mrbbc_core_natives.rb): size and push are native on class Bag, and
# the program defines size on its own class. `Bag.late` defines a native size on String, `Bag.mod` one on Sized; the environment's
# CASE chooses.
class Own
  def size = :own
end
module Sized
end
def size_of(x) = x.size
def add(x, v) = x.push(v)
bag = Bag.new
a = [1]
p [size_of(a), size_of("abc"), size_of({ a: 1 }), size_of(bag), size_of(Own.new)]
p [add(a, 2), add(bag, 3), size_of(a)]
p Marshal.dump(Own.new)  # a gem's Marshal, not the core's of plain data
begin
  if Bag.late?
    Bag.late
  else
    Bag.mod
    class Array
      include Sized
    end
  end
  p :defined
rescue NotImplementedError => e
  p e.message
end
