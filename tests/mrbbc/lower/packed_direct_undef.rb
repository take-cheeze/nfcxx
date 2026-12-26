# PACKED_DIRECT with what turns the binding off for the whole program: an undefined member, an alias of one, a singleton
# class's extend, and a method made by define_method.
P = Struct.packed(a: :u32, b: :u32, c: :u32, d: :u32)
class P
  undef_method :b
  alias_method :aa, :a
  define_method(:c) { 33 }
end
module E
  def d = 44
end
x = P.new(1, 2, 3, 4)
y = P.new(1, 2, 3, 4)
y.extend(E)
r = []
[x, y].each do |o|
  b = begin
    o.b
  rescue NoMethodError
    :undefined
  end
  o.a += 10
  r << [o.a, o.aa, b, o.c, o.d, o.to_a]
end
r
