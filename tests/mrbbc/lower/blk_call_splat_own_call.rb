# A program that defines its own call (a converter class) calling a lambda, a proc and a kept block with a splat of
# arguments (`@callable.call(*values)`), with positional ones, and a Symbol block kept as &names and called
class Conv
  def initialize(callable) = @callable = callable
  def call(*values)
    @callable.call(*values)
  rescue StandardError => e
    "failed #{e.class}"
  end
end

class Item
  def initialize(n) = @n = n
  def names = ["n#{@n}"]
end

def index_by(items, &names) = items.flat_map { |item| names.call(item) }
def keep(&blk) = blk

def all
  one = ->(value) { value }
  out = [Conv.new(one).call('x'), Conv.new(->(a, b) { a + b }).call(1, 2), Conv.new(one).call(1, 2)]
  out << Conv.new(keep { |*a| a.size }).call(4, 5, 6) << Conv.new(one).call(*['splat'])
  args = [3, 4]
  out << ->(a, b) { a * b }.call(*args)
  out << index_by([Item.new(1), Item.new(2)], &:names)
  out
end

all
