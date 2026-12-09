# The first ivars of an object live in slots inside it (MObj's slot[]), the rest in nodes of their own; a class learns
# how many slots its instances need. The values in slots must survive collections, dup and clone must copy every ivar,
# and remove_instance_variable must unlink a slot as it unlinks a node.
class P
  attr_reader :a, :b, :c
  def initialize(a, b, c)
    @a = a
    @b = b
    @c = c
  end
  def drop_b
    remove_instance_variable(:@b)
  end
  def set_b(v)
    @b = v
  end
end

# more ivars than the slots the most a class learns (8), set in two steps
class Wide
  def initialize(n)
    @v0 = "s#{n}"
    @v1 = [n]
    @v2 = { n => n }
    @v3 = n * 1.5
    @v4 = "t#{n}"
  end
  def more(n)
    @v5 = "u#{n}"
    @v6 = [n, n]
    @v7 = n.to_s * 2
    @v8 = "w#{n}"
    @v9 = [n.to_s]
    @v10 = n + 10
    self
  end
  def sum
    [@v0, @v1, @v2, @v3, @v4, @v5, @v6, @v7, @v8, @v9, @v10]
  end
end

# a class whose instances get their ivars after new, one by one
class Late
  def put(k, v)
    case k
    when 0 then @p = v
    when 1 then @q = v
    else @r = v
    end
    self
  end
  def get = [@p, @q, @r]
end

class Copied
  attr_reader :x, :y, :log
  def initialize(x, y)
    @x = x
    @y = y
  end
  def initialize_copy(o)
    @log = "copied #{o.x}"
  end
  def bump
    @x = "#{@x}!"
    self
  end
end

ps = []
i = 0
while i < 300
  ps << P.new("a#{i}", [i, "b#{i}"], { c: "c#{i}" })
  i += 1
end
dropped = ps[5].drop_b
ps[5].set_b("new b")
ws = (0...40).map { |n| Wide.new(n) }
ws.each_with_index { |w, n| w.more(n) if n.even? }
late = (0...50).map { |n| Late.new.put(n % 3, "l#{n}").put((n + 1) % 3, [n]) }
c = Copied.new("x", ["y"])
d = c.dup.bump
e = c.clone.bump.bump
g = (0...100).map { |n| Wide.new(n).more(n).dup }
junk = (0...2000).map { |n| "junk#{n}" * 3 }
r = [ps.map { |p| [p.a, p.b, p.c[:c]] }.flatten.join(",").size, ps[7].b, dropped, ps[5].b, ps[299].c,
 ws[3].sum, ws[4].sum, ws.count { |w| w.sum[10] }, late[10].get, late[11].get, late[49].get,
 [c.x, c.y, c.log], [d.x, d.y, d.log], [e.x, e.y, e.log],
 g[42].sum, g.map { |w| w.sum[8] }.join.size, junk.size]
r
