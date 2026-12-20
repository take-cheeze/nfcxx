# Hash#update with keyword pairs and with a hash, alone or in a program that defines `update` on its own class (ActiveSupport's XmlMini
# PARSING.update("double" => ..., "dateTime" => ...))
class Foo
  def update(x) = :foo
end
h = {a: 1}
h.update(b: 2)
h.update({c: 3})
h.update("s" => 4, "t" => 5)
h.update({a: 5}) { |k, o, n| o + n }
[h.keys.size, h[:a], h["t"], Foo.new.update(1)]
