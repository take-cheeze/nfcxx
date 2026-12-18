# A proxy whose method_missing forwards to an Array: names that are builtins of Array and Hash (size, first, sort, map with a
# block, include?, join) reach it, as do names that are not; Object's own methods (to_s, class, respond_to?) do not; and the
# builtins of an Array, a Hash and a String receiver are unaffected in a program that defines method_missing.
class Proxy
  def initialize(a) = @a = a
  def method_missing(name, *args, &block)
    if @a.respond_to?(name)
      @a.send(name, *args, &block)
    else
      super
    end
  end
  def respond_to_missing?(name, include_private = false) = @a.respond_to?(name, include_private) || super
end
p1 = Proxy.new([3, 1, 2])
err = begin
  p1.zork
rescue NoMethodError => e
  e.class
end
r = [p1.size, p1.first, p1.sort, p1.map { |x| x * 2 }, p1.include?(2), p1.join('-'), p1.select { |x| x > 1 }, p1.count,
     p1.class, p1.is_a?(Proxy), p1.respond_to?(:size), p1.respond_to?(:zork), err,
     [1, 2].size, { a: 1 }.size, 'abc'.size, [3, 1].sort, [1, 2].map { |x| x + 1 }, [[1], [2]].map(&:first),
     [].respond_to?(:map), {}.respond_to?(:each_pair), 'x'.respond_to?(:upcase), [].respond_to?(:upcase)]
r
