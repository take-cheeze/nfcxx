# define_method and define_singleton_method with a Method object, which is bound to each receiver
module Parser
  def self.html(text, mode: :strict, &block) = [name, text, mode, block&.call]
  define_singleton_method(:parse, Parser.method(:html))
  class << self
    def size = 3
  end
  define_singleton_method(:count, method(:size))
end
p Parser.parse("a"), Parser.parse("b", mode: :loose) { 1 }, Parser.count
class Base
  attr_reader :n

  def initialize(n) = @n = n
  def twice(by = 2) = n * by
end
class Derived < Base
  define_method(:doubled, Base.new(100).method(:twice))
end
p Derived.new(4).doubled, Derived.new(4).doubled(5), Derived.instance_method(:doubled).arity
one = Base.new(7)
one.define_singleton_method(:again, one.method(:twice))
p one.again, one.singleton_methods
