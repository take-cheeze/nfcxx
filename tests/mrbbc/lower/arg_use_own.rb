# ARG_USE off: the program's own String#b, to_s and size change the receiver, and method_missing gets the arguments.
class String
  def b = self << "b"
  def size = (self << "s").length
end
def len(x) = x.size
class Ghost
  def method_missing(n, *a) = a[0] << n.to_s
  def respond_to_missing?(*) = true
end
class Look
  def look(x) = x.length
end
def ask(g) = g.look("lit")
def f = ["lit".b, len("lit"), ask(Ghost.new), ask(Look.new)]
p f, f
