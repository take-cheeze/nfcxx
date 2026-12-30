# Ractors with the lowered code's inline caches on (RT_CFLAGS="-DMRBBC_THREADS=1 -pthread"
# MRBBC_LOWER_FLAGS="--thread-state"; run.sh skips thread_ractor_* without the runtime's threads): the cells of the
# sends, instance variables, operators and news below are each thread's own, so eight Ractors that run the same sites with
# receivers of other classes in another order get what one thread gets. The .want is CRuby 4.0's of the same work done in
# turn (its Ractors may not read the starter's variables).
class Shape
  attr_reader :w
  def initialize(w); @w = w; end
  def area; 0; end
  def +(other); self.class.new(@w + other.w); end
end
class Sq < Shape
  def area; @w * @w; end
end
class Rect < Shape
  def initialize(w); super; @h = w + 1; end
  def area; @w * @h; end
end
class Tri < Shape
  def initialize(w); super; @h = 2 * w; @k = :tri; end
  def area; @w * @h / 2; end
  def kind; @k; end
end
KINDS = [Sq, Rect, Tri].freeze
def work(seed, n)
  total = 0
  acc = KINDS[seed % 3].new(1)
  names = {}
  i = 0
  while i < n
    s = KINDS[(i + seed) % 3].new(i % 7 + 1)
    total += s.area + s.w
    acc = acc + s if i % 5 == seed % 5
    total += acc.area % 11
    names["#{s.class.name}#{i % 4}"] = i if i % 97 == 0
    total += s.kind.size if s.respond_to?(:kind)
    i += 1
  end
  [total, acc.w, acc.class.name, names.size]
end
want = (0...8).map { |seed| work(seed, 20_000) }
rs = (0...8).map { |seed| ThreadRactor.new { work(seed, 20_000) } }
again = (0...8).map { |seed| work(7 - seed, 20_000) } # (the starter's own cells meanwhile)
got = rs.map { |r| ThreadRactor.value_of(r) }
[got == want, again == want.reverse, got[0], got[7]]
