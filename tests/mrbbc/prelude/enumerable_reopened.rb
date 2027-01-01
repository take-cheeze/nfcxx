# frozen_string_literal: true
# allow-core-redef

# A method that a program adds to Enumerable is one of the core collections too (ActiveSupport index_with), and a builtin comes first
module Enumerable
  def index_with(default = (no_default = true))
    if block_given?
      result = {}
      each { |elem| result[elem] = yield(elem) }
      result
    elsif no_default
      to_enum(:index_with) { size if respond_to?(:size) }
    else
      result = {}
      each { |elem| result[elem] = default }
      result
    end
  end
  def index_by
    result = {}
    each { |e| result[yield(e)] = e }
    result
  end
end
def a(names, d) = names.index_with { d }
def b(*names, default: 5) = names.index_with { default }
p a([:x], 1), a(1..2, 3), b(:x), [1].index_with(4), [1].index_by { |x| x }
def c(names, default) = names.index_with(default)
p c([:u], 9)
module Enumerable
  def tagged(tag = :none) = [tag, map { |x| x }]
  def first = :enumerable
  def size = :enumerable
end
Pair = Struct.new(:left, :right)
class Mine
  include Enumerable
  def each = yield(1)
end
class Sub < Array; end
p [1].tagged, { a: 1 }.tagged(2), (1..2).tagged, Set[1].tagged, Pair.new(1, 2).tagged, Sub.new([3]).tagged(:s), Mine.new.tagged
p [1].first, [1].size, { a: 1 }.size, Pair.new(1, 2).size, Mine.new.first, Mine.new.size
p [1].respond_to?(:tagged), 1.respond_to?(:tagged), "a".respond_to?(:tagged), Array.include?(Enumerable), Sub.method_defined?(:tagged)
