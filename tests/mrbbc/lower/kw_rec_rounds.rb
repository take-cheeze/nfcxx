# KW_REC: the literal keywords of a compact send are the pairs in the caller's registers, which a method that only binds
# its keywords (KEY_P, KARG, KEYEND) reads as a record; any other callee gets their Hash. One site calls, in turn, receivers
# whose method of the name binds keywords, takes `**rest` (and keeps and changes it), takes the Hash as a positional
# argument, is method_missing, a define_method body, a method with a zsuper, or is redefined between rounds; the errors
# of a missing and an unknown keyword read as before, and a call without keywords of a method with defaults makes no Hash.
# (A default that reads an earlier keyword, and one with an effect before an unknown keyword's error, differ from CRuby with
# or without the records, so the defaults here read the positional parameter only.)
class KrBind
  def go(x, a:, b: x + 1, c: [x, 5].max)
    x + a * 100 + b * 10_000 + c
  end
  def opt(x = 1, a: 2, b: "s#{x}")
    "#{x}/#{a}/#{b}"
  end
  def blk(a:, b: 0)
    yield(a) + b
  end
  def fact(n:, acc: 1)
    n <= 1 ? acc : fact(acc: acc * n, n: n - 1)
  end
  def late(a:, b: 5)
    -> { a + b }
  end
end
class KrRest
  attr_reader :kept
  def initialize = @kept = []
  def go(x, **o)
    @kept << o
    o[:seen] = x
    x + o.size
  end
  def opt(*a, **o) = "#{a.inspect}/#{o.inspect}"
end
class KrPos
  attr_reader :kept
  def initialize = @kept = []
  def go(x, o)
    @kept << o
    o[:pos] = true
    x + o.size * 3
  end
  def opt(x = nil, o = {}) = "#{x.inspect}/#{o.inspect}"
end
class KrMissing
  def method_missing(name, *args, **kw, &b)
    "#{name}:#{args.inspect}:#{kw.inspect}"
  end
  def respond_to_missing?(*) = true
end
class KrDm
  define_method(:go) { |x, a:, b: 7| x + a + b }
end
class KrBase
  def go(x, a:, b: 3, c: 4) = [x, a, b, c]
end
class KrSuper < KrBase
  def go(x, a:, b: 30, c: 40)
    super + [b]
  end
end
class KrLater
  def go(x, a:, b: 1, c: 2) = x + a + b + c
end
def kr_site(o, n)
  o.go(n, a: n + 1, b: n * 2)
end
def kr_order(o, n)
  o.go(n, c: 9, b: n, a: 1)
end
def kr_missing_kw(o, n)
  o.go(n, b: 1)
rescue ArgumentError => e
  e.message
end
def kr_unknown(o, n)
  o.go(n, a: 1, zz: 2, yy: 3)
rescue ArgumentError => e
  e.message
end
def kr_both(o, n)
  o.go(n, zz: 2)
rescue ArgumentError => e
  e.message
end
def kr_none(o, n)
  o.go(n)
rescue ArgumentError => e
  e.message
end
def kr_splat(o, n, h)
  [o.go(n, **h), (o.go(n, a: 5, **h) rescue "dup")]
rescue ArgumentError => e
  e.message
end
def kr_nested(o, n)
  o.go(n, a: o.go(1, a: 1, b: 1, c: 1).to_s.size, b: o.go(2, a: 2).to_s.size)
end
def kr_opt(o, n)
  [o.opt, o.opt(n), o.opt(n, a: 3), o.opt(b: "k", a: n), (o.opt(n, q: 1) rescue "unknown")]
end
objs = [KrBind.new, KrRest.new, KrPos.new, KrMissing.new, KrDm.new, KrSuper.new, KrLater.new]
out = []
3.times do |round|
  4.times do |n|
    objs.each do |o|
      out << (kr_site(o, n) rescue "E1") << (kr_order(o, n) rescue "E2") << kr_missing_kw(o, n) << kr_unknown(o, n)
      out << kr_both(o, n) << kr_none(o, n) << kr_splat(o, n, { a: 1, b: 2 }) << kr_splat(o, n, {}) << (kr_nested(o, n) rescue "E3")
    end
    out << kr_opt(objs[0], n) << kr_opt(objs[1], n) << kr_opt(objs[2], n)
  end
  if round == 0
    class KrLater
      def go(x, **o) = x + o.size * 1000
    end
  elsif round == 1
    class KrLater
      def go(x, a: 0, d: 4) = x + a + d
    end
    class KrBind
      def go(x, a:, b: 2)
        [x, a, b]
      end
    end
  end
end
# the same site with a core receiver: no method answers, and the site's builtin reads the Hash
class KrCore
  def round(half:) = "r#{half}"
  def step(by:, to:) = [by, to]
end
def kr_round(o) = o.round(half: :even)
def kr_step(o) = o.step(by: 2, to: 7)
core = [kr_round(2.5), kr_round(KrCore.new), kr_round(3.5), kr_step(KrCore.new), kr_step(1).to_a, kr_step(KrCore.new)]
b = objs[0]
lam = b.late(a: 3)
junk = (1..2000).map { |i| "j#{i}" }
strs = (1..300).map { |i| b.opt(i, b: "v#{i}", a: junk[i]) }
[out.size, out.map(&:to_s).join(",").size, out.first(70), out.last(40),
 objs[1].kept.first(3), objs[1].kept.size, objs[2].kept.first(3), objs[2].kept.size,
 b.blk(a: 4) { |v| v * 2 }, b.blk(b: 1, a: 4) { |v| break v * 3 }, b.fact(n: 10), b.fact(n: 5, acc: 2),
 lam.call, b.late(b: 1, a: 1).call, strs.last, strs.size, core].inspect
