# The ArgumentError of a wrong argument count names the range the parameters take (CRuby's `expected 1..3`, `expected 1+`),
# for new, a method call, a send, a Method, super, a define_method body, a lambda, and Struct and Exception subclasses; a
# missing or unknown keyword is named as a Symbol.
class AemOpt
  def initialize(a = 1, b = 2, c = 3); end
end

class AemReq
  def initialize(a, b); end

  def m(a, b); end
end

class AemMix
  def initialize(a, b = 1, c = 2); end

  def m(a, b = 1, c = 2); end

  def o(a = 1, b = 2, c = 3); end

  def self.s(a, b = 1, c = 2); end
end

class AemRest
  def initialize(a, *r); end

  def m(a, *r); end

  def post(a, *r, z); end

  def opt_post(a, b = 1, z); end

  def all(a, b = 1, *r, y, z); end
end

class AemKw
  def initialize(a, k:); end

  def req(a, k:); end

  def opt(a, k: 1); end

  def two(k:, j:); end

  def mix(a, b = 1, k: 1); end

  def only(k: 1); end
end

class AemBase
  def m(a, b = 1); end
end

class AemSub < AemBase
  def m(*a)
    super(1, 2, 3)
  end

  def z; end
end

class AemDm
  define_method(:d) { |a, b = 1| a }
  define_method(:e) { |a, b| a }
end

class AemStruct < Struct.new(:a)
  def initialize(a, b = 1)
    super(a)
  end
end

class AemError < StandardError
  def initialize(a, b = 1)
    super(a)
  end
end

module AemMod
  def mf(a, b = 1); end
  module_function :mf
end

def aem_top(a, b = 1); end

def aem_post(a, *r, z); end

def aem_none; end

def aem_kw(a, k: 1, **o); end

def aem
  yield
rescue ArgumentError => e
  e.message
end

def aem_yield3
  yield 1, 2, 3
end

l = ->(a, b = 1) {}
l3 = ->(a, *r) {}
l0 = -> {}
o = AemMix.new(1)
rs = AemRest.new(1)
kw = AemKw.new(1, k: 1)
r = [aem { AemOpt.new(1, 2, 3, 4) }, aem { AemReq.new(1) }, aem { AemReq.new(1, 2, 3) }, aem { AemReq.new(1, 2).m(1) },
     aem { AemReq.new(1, 2).m(1, 2, 3) }, aem { AemMix.new }, aem { AemMix.new(1, 2, 3, 4) }, aem { o.m },
     aem { o.m(1, 2, 3, 4) }, aem { o.o(1, 2, 3, 4) }, aem { AemMix.s }, aem { AemMix.s(1, 2, 3, 4) },
     aem { AemRest.new }, aem { rs.m }, aem { rs.post(1) }, aem { rs.post }, aem { rs.opt_post(1) },
     aem { rs.opt_post(1, 2, 3, 4) }, aem { rs.all(1, 2) }, aem { rs.all },
     aem { AemKw.new(1) }, aem { kw.req(1) }, aem { kw.opt }, aem { kw.opt(1, 2) }, aem { kw.two(k: 1) },
     aem { kw.opt(1, z: 2) }, aem { kw.only(z: 1, y: 2) }, aem { kw.only("s" => 1) }, aem { kw.mix(1, 2, 3) },
     aem { kw.mix(k: 1) }, aem { kw.opt(k: 1) }, aem { kw.only(1) },
     aem { AemReq.new(1, 2).m(k: 1) }, aem { AemSub.new.z(k: 1) }, aem { AemSub.new.z(1) }, aem { o.m(1, 2, 3, k: 4) },
     aem { l.call }, aem { l.call(1, 2, 3) }, aem { l.(1, 2, 3) }, aem { l[1, 2, 3] }, aem { l3.call }, aem { l0.call(1) },
     aem { aem_yield3(&l) }, aem { AemSub.new.m }, aem { AemDm.new.d }, aem { AemDm.new.d(1, 2, 3) }, aem { AemDm.new.e(1) },
     aem { AemStruct.new }, aem { AemStruct.new(1, 2, 3) }, aem { AemError.new }, aem { AemError.new(1, 2, 3) },
     aem { AemError.exception(1, 2, 3) }, aem { raise AemError },
     aem { aem_top }, aem { aem_top(1, 2, 3) }, aem { aem_post(1) }, aem { aem_none(1) }, aem { aem_none(k: 1) },
     aem { aem_kw }, aem { aem_kw(1, 2) }, aem { o.send(:m) }, aem { o.public_send(:m, 1, 2, 3, 4) },
     aem { o.method(:m).call }, aem { o.method(:m).call(1, 2, 3, 4) }, aem { AemMod.mf }, aem { AemMod.mf(1, 2, 3) },
     aem { aem_top(*[1, 2, 3]) }, aem { aem_top(*[]) }]
r
