# a core method without a block, whose enumerator's value is the method's
h = { a: 1, b: 2, c: 3 }
p h.transform_values.with_index { |v, i| v * 10 + i }
p h.transform_values.with_index(1) { |_v, i| i }
k = h.dup
p k.select!.with_index { |(_key, v), i| v + i > 2 }, k
k = h.dup
p k.delete_if.with_index { |(_key, _v), i| i == 0 }
p h.transform_values.next
class Object < BasicObject # reopened with the superclass it has
  def reopened = :yes
end
p 1.reopened
p Set[1, 2].sum, Set[1, 2].sum { |x| x * 2 }, Set[1.5].sum(1)
