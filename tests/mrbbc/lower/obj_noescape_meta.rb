# Objects that do not escape, seen through send, public_send, instance_variable_get and instance_variable_set (the pinned
# mruby has none of them: obj_noescape_meta.want is CRuby's run). A method reached through send keeps what it is passed as
# far as the lowering knows, an instance that gained an instance variable is not reused as one with the initializer's, and
# a producer whose result a caller keeps through send hands it over whole.
class P
  attr_reader :a, :b
  def initialize(a, b)
    @a = a
    @b = b
  end

  def plus(o)
    P.new(@a + o.a, @b + o.b)
  end

  def stash(o)
    $s << o
    self
  end

  def to_s
    "#{@a}/#{@b}"
  end
end

$s = []

def via_send(n)
  acc = P.new(0, 0)
  i = 0
  while i < n
    t = P.new(i, 1)
    acc.send(:stash, t)
    acc = acc.plus(P.new(1, 1))
    i += 1
  end
  acc.to_s
end

def via_ivar(n)
  out = []
  i = 0
  while i < n
    t = P.new(i, i)
    t.instance_variable_set(:@c, i * 3)
    out << t if i.odd?
    P.new(0, 0).plus(P.new(0, 0))
    i += 1
  end
  out.map { |o| [o.to_s, o.instance_variable_get(:@c)] }
end

def via_public_send(n)
  acc = P.new(0, 0)
  i = 0
  while i < n
    acc = acc.public_send(:plus, P.new(i, 2))
    i += 1
  end
  acc.to_s
end

def kept_by_send(n)
  keep = []
  i = 0
  while i < n
    keep << P.new(1, 1).send(:plus, P.new(i, 0))
    P.new(5, 5).plus(P.new(5, 5))
    i += 1
  end
  keep.map(&:to_s).join(",")
end

[via_send(4), $s.map(&:to_s).join(","), via_ivar(4), via_public_send(4), kept_by_send(3)]
