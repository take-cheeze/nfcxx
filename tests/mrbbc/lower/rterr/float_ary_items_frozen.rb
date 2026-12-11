# A Float item stored unboxed (emit_ary_set_flt) only into an Array that is not frozen: after freeze (which does not read
# the items) the store raises FrozenError, and the items stored unboxed before are still read right.
def scale(a, k)
  i = 0
  while i < a.size
    a[i] = a[i] * k
    i += 1
  end
  a
end
a = [1.5, 2.5]
scale(a, 2.0)
a.freeze
raise "bad" unless a[0] + a[1] == 8.0
scale(a, 2.0)
