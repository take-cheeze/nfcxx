# Array#[]= inline (emit_ary_set) writes only an Array that is not frozen: a frozen one raises FrozenError.
def set(a, i, v)
  a[i] = v
end
a = [1, 2, 3]
3.times { |i| set(a, i, i * 2) }
a.freeze
x = a[1] + a.size
set(a, 1, x)
