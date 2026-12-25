# JOIN_OWN and STR_ARG off: the program's own join on an Array, on a subclass, and on a class of its own.
class Array
  def join(s = "-")
    s << "." unless s.frozen?
    "own(#{size}#{s})"
  end
end
class Path
  def join(s) = "path/#{s}"
end
def f(x) = "<" + x.join(",") + ">"
def g(x) = "<#{x.join(',')}>"
p f([1, 2]), f([1, 2]), g([3]), g([3]), f(Path.new), g(Path.new)
