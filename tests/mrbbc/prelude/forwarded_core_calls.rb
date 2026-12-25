# A method that passes (...) on to a core receiver's method of the same name (Active Support's delegate)
class Fw
  def initialize(t) = @t = t
  def text = @t
  def size(...)
    _ = text
    _.size(...)
  end
  def match?(...) = text.match?(...)
  def =~(...)
    text.=~(...)
  end
  def <=>(...)
    text.<=>(...)
  end
  def default=(arg)
    text.default=(arg)
  end
end
f = Fw.new("abc")
p f.size
p f.match?(/c/)
p f =~ /c/
p f <=> "abd"
class Fl
  def initialize(t) = @t = t
  def each_slice(...) = @t.each_slice(...)
  def map(...) = @t.map(...)
  def upcase(...) = @t.upcase(...)
  def include?(...) = @t.include?(...)
  def nope(...) = @t.nope(...)
end
l = Fl.new([1, 2, 3])
l.each_slice(2) { |x| p x }
p l.map { |x| x + 1 }, l.map.to_a, l.include?(2), Fl.new("ab").upcase, Fl.new("ab").include?("z")
begin
  l.nope(1)
rescue NoMethodError => e
  p e.name
end
