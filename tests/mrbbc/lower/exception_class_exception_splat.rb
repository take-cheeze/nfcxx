# Klass.exception with a splat or keywords: the class form runs the initialize that new would, with the keywords as a
# positional Hash (Exception.exception is a C function of *args in CRuby; an empty `**h` is no argument); the instance
# form takes no argument or one. A program's own exception still wins.
class CsAny < StandardError
  attr_reader :a, :k

  def initialize(*a, **k)
    @a = a
    @k = k
    super("x")
  end
end

class CsTwo < StandardError
  attr_reader :a, :h

  def initialize(a, h)
    @a = a
    @h = h
  end
end

class CsKw < StandardError
  def initialize(msg, k: nil)
    super(msg)
  end
end

class CsOnlyKw < StandardError
  attr_reader :k

  def initialize(k: 0)
    @k = k
  end
end

class CsOpt < StandardError
  attr_reader :a

  def initialize(a = :none)
    @a = a
  end
end

class CsOwn < StandardError
  def self.exception(*a, **k) = new("own#{a.size}/#{k.size}")
end

class CsOther
  def exception(*a, k: 0) = [:other, a, k]
end

def cs_seen
  yield
rescue ArgumentError => e
  [e.class, e.message]
end

# (a Hash as its pairs: the text does not depend on the Hash#inspect form)
def cs_flat(v) = v.is_a?(Hash) ? [:h, v.to_a] : v

def cs_pair(e) = [e.a.map { |v| cs_flat(v) }, e.k.to_a]

o = { k: 5 }
em = {}
args = [1, 2]
big = (1..40).to_a
b = CsTwo.exception(1, k: 3)
q = RuntimeError.new("q")
r = [cs_pair(CsAny.exception(1, k: 3)), cs_pair(CsAny.exception(k: 1)), cs_pair(CsAny.exception(1, **o)),
     cs_pair(CsAny.exception(**em)), cs_pair(CsAny.exception(1, **em)), [b.a, cs_flat(b.h)],
     cs_seen { CsKw.exception("m", k: 3) }, cs_seen { CsOnlyKw.exception(k: 1) }, cs_seen { CsOnlyKw.exception(**o) },
     CsOnlyKw.exception(**em).k, cs_flat(CsOpt.exception(k: 1).a), CsOpt.exception(**em).a,
     cs_pair(CsAny.exception(*args)), cs_pair(CsAny.exception(*args, k: 1)), cs_pair(CsAny.exception(*[])),
     cs_pair(CsAny.exception(0, *args)), cs_pair(CsAny.exception(*args, **o)), cs_pair(CsAny.exception(*args, **em)),
     CsAny.exception(*big).a.size, cs_flat(CsAny.exception(*big, **o).a.last),
     CsTwo.exception(*args).h, cs_seen { CsTwo.exception(*[1]) }, RuntimeError.exception(*["m"]).message,
     cs_seen { RuntimeError.exception(*args) }, cs_seen { RuntimeError.exception("a", k: 1) },
     q.exception(*[]).equal?(q), q.exception(*["n"]).message, cs_seen { q.exception(*args) },
     cs_seen { q.exception("a", k: 1) }, q.exception(**em).equal?(q), q.exception(*[q]).equal?(q),
     CsOwn.exception(*args).message, CsOwn.exception(1, k: 2).message, CsOwn.exception(*args, **o).message,
     CsOther.new.exception(*args), CsOther.new.exception(1, k: 5), args, o.to_a, em.to_a]
r
