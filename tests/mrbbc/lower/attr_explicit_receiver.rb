# attr_* of an explicit receiver (and a literal send of one), and of a name made at run time: the accessors read the
# instance variables the methods set, and instance_variables lists them
class K
  def initialize; @a = 1; @bb = 2; @c = 3; @d = 4; @val = 5; end
  n = "val".to_sym
  attr_reader n
end
K.attr_reader(:a)
K.attr_accessor(:bb)
K.send(:attr_reader, :c)
K.__send__(:attr_writer, "d")
K.public_send(:attr_accessor, :e, :f)
class L < K
  def d; @d; end
end
k = K.new
k.bb += 10
k.d = 40
k.e = 6
l = L.new
l.d = 44
[k.a, k.bb, k.c, k.val, k.e, k.f, k.instance_variables, l.d, l.a, l.respond_to?(:f=), k.respond_to?(:d)]
