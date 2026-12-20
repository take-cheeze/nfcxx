# Hash#slice, except, dig, values_at and Array#concat (with a splat too) in a program that defines the same names on its own class
# (json's `options.slice(*PARSER_OPTIONS)`)
class Foo
  def slice(*a) = [:foo_slice, a.size]
  def except(*a) = [:foo_except]
  def dig(*a) = [:foo_dig]
  def values_at(*a) = [:foo_values]
  def concat(*a) = [:foo_concat]
end
h = {a: 1, b: 2, c: 3}
keys = [:a, :c]
[h.slice(*keys).keys, h.slice(:b).keys, h.except(*keys).keys, h.except(:a).keys, {a: {b: 4}}.dig(:a, :b), h.values_at(*keys), h.values_at(:b),
 [1].concat([2], [3]), [1].concat(*[[2], [3]]), Foo.new.slice(*keys), Foo.new.except(:a), Foo.new.dig(:a), Foo.new.values_at(1), Foo.new.concat(1)]
