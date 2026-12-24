# Every way a method's block is read after its entry: the copy ENTER makes is left out only where there is none.
class Base
  def sup(x) = block_given? ? yield(x) : :none
  def zsup(x) = block_given? ? yield(x) : :none
end
class Reads < Base
  def plain(x) = x
  def direct(x) = yield(x)
  def nested(x) = [1, 2].map { |i| yield(i + x) }
  def deep(x) = [1].map { |i| [2].map { |j| yield(i + j + x) } }
  def named(x, &b) = b
  def named_nested(x, &b) = [x].map { |i| b.call(i) }
  def named_set(x, &b)
    [1].each { b = nil }
    b
  end
  def given() = block_given?
  def given_nested() = [1].map { block_given? }
  def pass(x, &b) = direct(x, &b)
  def sup(x) = super(x + 1)
  def zsup(x) = super
  def zsup_nested(x) = [x].map { |i| direct(i) { |v| yield(v) } }
  def optional(x, y = 2, *r, k: 3) = [x, y, r, k]
  def optional_yield(x, y = 2, *r, k: 3) = yield(x, y, r, k)
end
r = Reads.new
out = []
out.push(r.plain(1), r.plain(1) { 2 })
out.push(r.direct(1) { |v| v + 1 }, r.nested(1) { |v| v * 2 }, r.deep(1) { |v| v * 3 })
out.push(r.named(1), r.named(1) { 5 }.call, r.named_nested(4) { |v| v + 1 }, r.named_set(1) { 1 })
out.push(r.given, r.given { 1 }, r.given_nested, r.given_nested { 1 })
out.push(r.pass(6) { |v| v + 1 }, r.sup(1), r.sup(1) { |v| v * 10 }, r.zsup(2), r.zsup(2) { |v| v * 10 })
out.push(r.zsup_nested(3) { |v| v + 100 })
out.push(r.optional(1), r.optional(1, 5, 6, k: 7) { 1 }, r.optional_yield(1, 5, 6, k: 7) { |*a| a })
begin
  r.direct(1)
rescue LocalJumpError => e
  out << e.class.to_s
end
out
