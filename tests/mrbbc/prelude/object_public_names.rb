# public methods of Object under a builtin name: a core class's own of the name comes first
class Object
  def to_json(*a) = "obj"
  def ord = 5
  def to_query(k) = "q"
end
class Symbol
  def as = 1
end
p :a.respond_to?(:symbol), 5.ord, "a".ord
class Mime
  def symbol = :mm
end
p({ Mime.new => 1, k: 2 }.transform_keys { |key| key.respond_to?(:symbol) ? key.symbol : key })
