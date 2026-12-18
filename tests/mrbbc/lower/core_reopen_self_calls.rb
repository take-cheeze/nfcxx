# A self call of merge! (with and without a block), slice, name, singleton_class? and singleton_class in a method of a
# reopened core class, or of a module whose self is one (ActiveSupport's Hash#slice!, deep_merge!, mattr_reader, autoload)
class Hash
  def combine!(other, &blk)
    merge!(other) { |_k, a, b| blk ? blk.call(a, b) : b }
  end

  def overwrite!(other)
    merge!(other)
  end

  def keep!(*keys)
    omit = slice(*self.keys - keys)
    kept = slice(*keys)
    clear
    merge!(kept)
    omit
  end

  def pick(a, b)
    slice(a, b)
  end
end

module Naming
  def full_name
    [name, "x"].compact.join("::")
  end

  def plain?
    !singleton_class?
  end
end

class Widget
  extend Naming
end

h = { a: 1, b: 2, c: 3 }
h.combine!({ b: 20, d: 4 }) { |a, b| a + b }
h.overwrite!({ c: 30 })
omit = h.keep!(:a, :b, :c)
[h.to_a, omit.to_a, { x: 1, y: 2, z: 3 }.pick(:x, :z).to_a, Widget.plain?, Widget.full_name]
