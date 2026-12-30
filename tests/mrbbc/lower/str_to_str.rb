# String#to_str: the String itself; of an instance of a subclass a String of its bytes (as to_s); a program's to_str on its
# own class is still the one called, and any other value has none.
class Text < String; end
class Conv
  def to_str = "conv"
end
def t
  yield
rescue NoMethodError => e
  e.message
end
s = "abc"
names = [:to_str]
vals = [s, Conv.new, 1, :a, nil, [1], 1.5, { a: 1 }]
x = Text.new("q")
out = [s.to_str, s.to_str.equal?(s), "x".respond_to?(:to_str), s.__send__(names[0]), x.to_str, x.to_str.class, x.to_str.equal?(x)]
out << vals.map { |v| t { v.to_str } } << Conv.new.to_str << t { 5.to_str } << "a" + Conv.new.to_str << ["x", "y"].map(&:to_str)
y = s.to_str
y << "!"
out << s << "lit".to_str.frozen?
out
