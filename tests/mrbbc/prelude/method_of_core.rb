# method(:name) of a core method that the prelude has
module Props
  def self.all(name) = constants.grep(/#{name}/).sort.flat_map(&method(:const_get))
  A1 = [1, 2]
  A2 = [3]
  B1 = [4]
end
p Props.all("A"), Props.all("1")
h = { a: 1 }
f = h.method(:fetch)
p f.call(:a), f.name, [:a].map(&h.method(:key?))
