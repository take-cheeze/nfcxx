# ARRAY_ELEMS: what the Arrays of a literal hold. A is what the code plainly stores; each case below gets a B (or something
# else) into the Array by another way, and the read after it must call B's method.
class A
  def tag = :a
  def n = 1
end
class B
  def tag = :b
  def n = 2.5
end
$global = nil
KEPT = []
class Box
  attr_reader :items
  attr_accessor :open
  def initialize
    @items = [A.new]
    @open = [A.new]
    @own = [A.new, A.new]
    @late = nil
  end
  def own_tags
    out = []
    i = 0
    while i < @own.size
      out << @own[i].tag
      i += 1
    end
    out
  end
  def first_tag = @items[0].tag
  def open_tag = @open[0].tag
  def add(x) = @items << x
  def late_tag
    @late ||= []
    @late.push(A.new) if @late.empty?
    @late[0].tag
  end
  def late_set(x) = (@late ||= [])[0] = x
  def into(list) = list.unshift(B.new)
  def give = @own
  def swap! = @own[0] = B.new
end
class Array
  def stash(x) = self[0] = x
end
class Keeper
  def each
    @got = yield
  end
  def got = @got
end
class Cases
  def by_own_method
    xs = [A.new]
    xs.stash(B.new)
    xs[0].tag
  end
  def mixed(flag, xs) = flag ? xs : 1
  def by_mixed_result
    xs = [A.new]
    mixed(false, xs)
    r = mixed(true, xs)
    r[0] = B.new
    xs[0].tag
  end
  def unused(xs) = xs.each { |x| x }
  def by_unused_result
    xs = [A.new]
    unused(xs)
    ys = [A.new]
    unused(ys)[0] = B.new
    [xs[0].tag, ys[0].tag]
  end
  def by_block_value
    xs = [A.new]
    ys = [1].map { xs }
    ys[0][0] = B.new
    zs = [A.new]
    [1].each { zs }
    k = Keeper.new
    ws = [A.new]
    k.each { ws }
    k.got[0] = B.new
    [xs[0].tag, zs[0].tag, ws[0].tag]
  end
  def by_enumerable
    xs = [A.new, A.new]
    [xs.any? { |x| x.n == 1 }, xs.map { |x| x.tag }, xs.find { |x| x.n == 1 }.tag, xs.each_with_index { |x, i| i }.size,
     xs.select { |x| x.n > 5 }.size, xs.inject(0) { |a, x| a + x.n }, xs[1].tag]
  end
  def plain
    xs = [A.new, A.new]
    xs << A.new
    [xs[0].tag, xs[-1].tag, xs[9].nil?, xs.first.n, xs.last.n, xs.size]
  end
  def by_local
    xs = [A.new]
    ys = xs
    ys[0] = B.new
    xs[0].tag
  end
  def by_param
    xs = [A.new]
    poke(xs)
    xs[0].tag
  end
  def poke(list) = list[0] = B.new
  def by_other_object
    xs = [A.new]
    Box.new.into(xs)
    xs[0].tag
  end
  def by_return
    b = Box.new
    b.give[0] = B.new
    b.own_tags
  end
  def by_reader
    b = Box.new
    b.items.unshift(B.new)
    [b.first_tag, b.items[0].tag]
  end
  def by_writer
    b = Box.new
    b.open = [B.new]
    b.open_tag
  end
  def by_block
    xs = [A.new]
    [1].each { xs[0] = B.new }
    xs[0].tag
  end
  def by_block_read
    xs = [A.new]
    f = -> { xs }
    f.call[0] = B.new
    xs[0].tag
  end
  def by_hash
    xs = [A.new]
    h = { k: xs }
    h[:k][0] = B.new
    xs[0].tag
  end
  def by_global
    xs = [A.new]
    $global = xs
    $global[0] = B.new
    xs[0].tag
  end
  def by_constant
    KEPT << A.new if KEPT.empty?
    xs = KEPT
    Object.const_get(:KEPT)[0] = B.new if false
    KEPT[0] = B.new
    xs[0].tag
  end
  def by_nested
    inner = [A.new]
    outer = [inner]
    outer[0][0] = B.new
    inner[0].tag
  end
  def by_each_result
    xs = [A.new]
    ys = xs.each { |x| x }
    ys[0] = B.new
    xs[0].tag
  end
  def by_range_store
    xs = [A.new, A.new]
    xs[0..1] = [B.new]
    [xs[0].tag, xs.size]
  end
  def by_splat
    xs = [A.new]
    rest(*xs)
    ys = [*xs, B.new]
    [xs[0].tag, ys[1].tag]
  end
  def rest(*all) = all[0] = B.new
  def by_concat
    xs = [A.new]
    ys = [B.new]
    xs.concat(ys)
    zs = [A.new].replace(ys)
    [xs[1].tag, zs[0].tag, ys[0].tag]
  end
  def by_insert
    xs = [A.new]
    xs.insert(0, B.new)
    xs.fill(B.new) if xs.size > 5
    [xs[0].tag, xs[1].tag]
  end
  def by_join(flag)
    xs = [A.new]
    ys = [B.new]
    zs = flag ? xs : ys
    zs[0].tag
  end
  def by_send
    xs = [A.new]
    xs.push(B.new, A.new)
    xs.unshift(B.new)
    [xs[0].tag, xs[1].tag, xs[2].tag, xs.pop.tag, xs.shift.tag, xs.size]
  end
  def by_index(i)
    xs = [A.new, B.new]
    [xs[i].class, xs[1.0].tag]
  end
  def by_map_bang
    xs = [A.new]
    xs.map! { B.new }
    xs[0].tag
  end
  def by_ensure
    xs = [A.new]
    begin
      raise "x"
    rescue
      xs[0] = B.new
    end
    xs[0].tag
  end
  def kept_class
    xs = [A.new, A.new]
    ys = xs.select { |x| x.n == 1 }
    xs.reverse!
    xs.freeze
    [xs[0].tag, xs.frozen?, ys.size, xs.include?(nil), xs.first(1).size, xs.to_a.equal?(xs)]
  end
  def numbers
    xs = [1, 2, 3]
    xs << 4
    sum = 0
    i = 0
    while i < xs.size
      sum += xs[i]
      i += 1
    end
    ys = [1]
    ys << 2.5
    [sum, ys[1] + 1, xs[0] + xs[1], (xs[7] || 0) + 1]
  end
end
c = Cases.new
b = Box.new
out = [c.plain, c.by_local, c.by_param, c.by_other_object, c.by_return, c.by_reader, c.by_writer, c.by_block, c.by_block_read,
       c.by_hash, c.by_global, c.by_constant, c.by_nested, c.by_each_result, c.by_range_store, c.by_splat, c.by_concat,
       c.by_insert, c.by_join(true), c.by_join(false), c.by_send, c.by_index(0), c.by_index(0..0), c.by_map_bang, c.by_ensure,
       c.kept_class, c.numbers, c.by_own_method, c.by_mixed_result, c.by_unused_result, c.by_block_value, c.by_enumerable]
out << b.own_tags << b.late_tag
b.swap!
b.add(B.new)
b.late_set(B.new)
out << b.own_tags << b.late_tag << b.first_tag << b.items[1].tag
out
