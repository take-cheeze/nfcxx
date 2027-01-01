# Keyword calls run many times: the names of a body's keywords are found once (KW_NAMES), the few keys of a call are compared
# in place, and the Hash of the keywords that the bytecode rebuilds after KEYEND is not built where nothing reads it
# (KW_REBUILD). What must stay as it was: defaults, required keywords and their errors, unknown keywords, a `**` splat with
# String keys, more than eight keywords, a zsuper that passes the keywords' current values, a block and a rescue in the body,
# keywords of blocks and lambdas, and the same name as a keyword of two bodies.
class Base
  def conf(a: 1, b: 2)
    [:base, a, b]
  end
  def two(x, a:, b: x)
    [x, a, b]
  end
end
class Kw < Base
  def opt(a: 1, b: 2)
    a + b
  end
  def req(a:, b: 2)
    a * b
  end
  def conf(a: 10, b: 20)
    a += 1
    super
  end
  def with_block(a: 1, b: 2)
    [a, b].map { |v| v + a }
  end
  def with_rescue(a: 1, b: 2)
    Integer(a) + b
  rescue ArgumentError, TypeError
    [:bad, a, b]
  end
  def with_yield(a: 1)
    yield a
  end
  def many(a: 1, b: 2, c: 3, d: 4, e: 5, f: 6, g: 7, h: 8, i: 9, j: 10)
    a + b + c + d + e + f + g + h + i + j
  end
  def rest(a: 1, **o)
    [a, o]
  end
  def shadow(a: 1)
    a = a + 1
    b = { a: a }
    b
  end
  def inner(a: 1, b: 2)
    f = ->(a: 5, c: 6) { [a, c, b] }
    f.call + f.call(a: 7) + f.call(c: 9)
  end
end

k = Kw.new
out = []
3.times do |i|
  out << k.opt << k.opt(a: i) << k.opt(b: i) << k.opt(b: 4, a: 3)
  out << k.req(a: i) << k.req(b: 3, a: i)
  out << k.conf << k.conf(a: i) << k.conf(b: i, a: 5)
  out << k.two(i, a: 1) << k.two(i, b: 2, a: 1)
  out << k.with_block(a: i) << k.with_rescue(a: "1") << k.with_rescue(a: "x") << k.with_rescue(a: nil, b: i)
  out << k.with_yield { |v| v * 2 } << k.with_yield(a: i) { |v| v * 2 }
  out << k.many << k.many(j: 0, a: 0) << k.many(a: 0, b: 0, c: 0, d: 0, e: 0, f: 0, g: 0, h: 0, i: 0, j: i)
  out << k.rest(a: i, z: 1) << k.rest(z: 2)
  out << k.shadow << k.shadow(a: i) << k.inner << k.inner(a: i, b: 0)
  h = { a: i }
  out << k.opt(**h) << h
end
errs = []
2.times do
  [-> { k.req }, -> { k.req(b: 1) }, -> { k.opt(c: 1) }, -> { k.opt(a: 1, c: 1, d: 2) }, -> { k.opt(**{ "a" => 1 }) },
   -> { k.two(1) }, -> { k.many(k: 1) }].each do |f|
    begin
      f.call
    rescue ArgumentError => e
      errs << e.message
    end
  end
end
out << errs
blk = Proc.new { |x, a: 1, b: 2| [x, a, b] }
out << blk.call(0) << blk.call(0, b: 5) << [1, 2].map { |v, a: v| a }
out
