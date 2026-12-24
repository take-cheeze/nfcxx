# The ArgumentError of a wrong argument count names the required keywords of the method after the count (CRuby's
# `; required keyword: k`, `; required keywords: k, j`), for new, a method call, a singleton method, super, a define_method
# body, a send, a Method and a splat; a method of optional keywords only has no such part.
class AekKw
  def initialize(a, k:); end

  def req(a, k:); end

  def two(a, k:, j:); end

  def kw3(k:, j:, l:, o: 1); end

  def mix(a, b = 1, k:, o: 2); end

  def rest(a, *r, k:); end

  def opts(k:, **o) = o

  def only(k: 1); end

  def self.s(a, k:); end
  define_method(:dm) { |a, k:| a }
  define_method(:dm2) { |k:, j:| k }
end

class AekSub < AekKw
  def req(a, k:)
    super
  end

  def two(a, k:, j:)
    super(a, a, k: k, j: j)
  end
end

class AekError < StandardError
  def initialize(a, k:)
    super(a)
  end
end

def aek_top(a, k:, j:); end

def aek
  yield
rescue ArgumentError => e
  e.message
end

o = AekKw.new(1, k: 1)
s = AekSub.new(1, k: 1)
r = [aek { AekKw.new(1, 2, k: 1) }, aek { AekKw.new }, aek { o.req }, aek { o.req(1, 2) }, aek { o.req(1, 2, k: 1) },
     aek { o.req(k: 1) }, aek { o.two }, aek { o.two(1, 2, k: 1) }, aek { o.kw3(1) }, aek { o.mix }, aek { o.mix(1, 2, 3) },
     aek { o.rest }, aek { o.rest(k: 1) }, aek { o.opts(1, k: 1) }, aek { o.opts(k: 1, z: 1) }.keys, aek { o.only(1) },
     aek { AekKw.s }, aek { AekKw.s(1, 2) }, aek { o.dm }, aek { o.dm(1, 2, k: 1) }, aek { o.dm2(1) },
     aek { s.req(1, 2) }, aek { s.req }, aek { s.two(1, k: 1, j: 2) }, aek { AekError.new }, aek { AekError.new(1, 2, k: 1) },
     aek { aek_top }, aek { aek_top(1, 2, j: 1) }, aek { o.send(:two) }, aek { o.public_send(:kw3, 1, j: 1) },
     aek { o.method(:two).call(1, 2) }, aek { o.two(*[1, 2]) }, aek { o.two(*[]) }]
r
