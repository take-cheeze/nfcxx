# MM_MEMO (mrbbc_mm_wanted): whether a class's chain has a method_missing is kept by class for one method epoch. Each round
# asks a builtin's name of a program object at the same call site, then changes what the answer depends on: a method_missing
# defined in the class, one in a module included later, and a singleton one. (A method_missing of an extended module does
# not answer a builtin's name yet: mrbbc_mm_wanted asks only plain objects, which have nothing extended.)
module MmGhost
  def method_missing(name, *args)
    "ghost:#{name}:#{args.size}"
  end
end
class MmA
  def x = 1
end
class MmB
  def x = 2
end
class MmC
  def x = 3
end
class MmD
  def x = 4
end
def mm_probe(o)
  begin
    o.size.to_s
  rescue NoMethodError
    "nome"
  end
end
def mm_round(out, o)
  3.times { out << mm_probe(o) }
  out << o.respond_to?(:x) << o.is_a?(Object) << o.respond_to?(:size)
end
out = []
a = MmA.new
b = MmB.new
c = MmC.new
c2 = MmC.new
d = MmD.new
[a, b, c, c2, d].each { |o| mm_round(out, o) }
class MmA
  def method_missing(name, *args)
    "a:#{name}"
  end
end
[a, b, MmA.new].each { |o| mm_round(out, o) }
class MmB
  include MmGhost
end
[a, b, c].each { |o| mm_round(out, o) }
def c.method_missing(name, *args)
  "single:#{name}"
end
[c, c2, MmC.new].each { |o| mm_round(out, o) }
[d, MmD.new, c2].each { |o| mm_round(out, o) }
out.join(",")
