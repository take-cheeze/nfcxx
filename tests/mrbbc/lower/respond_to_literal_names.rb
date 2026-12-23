# respond_to? and method_defined? of literal names (a Symbol, a String): only those names need strings.
class Shape
  def area; 6; end

  def sides; 4; end

  def label; "s"; end

  private

  def secret; 1; end
end

s = Shape.new
r = [s.respond_to?(:area), s.respond_to?("sides"), s.respond_to?(:secret), s.respond_to?(:secret, true), s.respond_to?(:nope)]
r << Shape.method_defined?(:area) << Shape.method_defined?("sides") << Shape.method_defined?("nope") << s.area + s.sides
r
