# A `**obj` splat in a program that defines to_hash: an object with to_hash is converted with it, as CRuby does (the pinned
# mruby does not convert: CRuby's value, hashcat_to_hash.want); a Hash and nil are as before.
class C
  def initialize(h) = @h = h
  def to_hash = @h
end
class D
  def to_hash = 5
end
def kw(**o) = o.to_a
def both(*a, **o) = [a, o.to_a]
x = { b: 2, **C.new({ a: 1 }) }
e = begin
  { **D.new }
rescue TypeError => err
  [err.class, err.message]
end
f = begin
  { **Object.new }
rescue TypeError => err
  err.class
end
[x.to_a, kw(**C.new({ k: 3 })), both(1, **C.new({ a: 1 }), c: 3), both(**{}), e, f, { **{ z: 0 } }.to_a]
