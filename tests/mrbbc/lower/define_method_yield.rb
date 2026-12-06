# yield and block_given? in a define_method body read the block of the method the body was made in, as any block's do
# (CRuby's), not the block the defined method's call gives: a body made in a class body has none (block_given? false; its
# yield is CRuby's SyntaxError), one made in a method has that method's, even after the method has returned.
class Box
  define_method(:given) { block_given? }
  def self.make(name)
    define_method(name) { |v| block_given? ? yield(v) : :none }
    define_method(:"#{name}_nested") { |v| [v].map { |x| yield x } }
  end
end
Box.make(:twice) { |v| v * 2 }
Box.make(:plain)
b = Box.new
r = [b.given, b.given { }, b.__send__(:twice, 4), b.__send__(:twice, 5) { |v| v }, b.__send__(:twice_nested, 6), b.__send__(:plain, 1), b.__send__(:plain, 2) { }]
r
