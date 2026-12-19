# Builtins' names that the program also defines (a module's singleton methods, a class's readers): a core value's call
# stays the builtin's
module Util
  def self.uniq(list)
    list.size
  end

  def self.each_value(v)
    v
  end
end
class Rec
  attr_accessor :key, :owner

  def insert(c)
    c
  end

  def call(x)
    x
  end
end
a = [1, 1, 2]
h = {a: 1, b: 2}
seen = []
h.each_value { |v| seen << v }
pr = lambda { |x| x * 3 }
r = Rec.new
r.key = 5
[a.uniq, a.uniq { |x| x % 2 }, Util.uniq(a), seen, h.key(2), a.dup.insert(1, 9), pr.call(2), r.key, r.insert(4), r.call(6)]
