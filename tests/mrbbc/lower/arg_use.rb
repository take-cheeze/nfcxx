# ARG_USE: a String literal that a method of the program only reads is the site's one frozen String; one that it keeps, gives
# back, changes, asks for its identity or passes to code that is not known is a new String each time.
def reads(ind, x) = "#{ind}<#{x}>" + ind
def nested(ind, d) = d == 0 ? ind + "." : nested2(ind, d - 1)
def nested2(ind, d) = d > 5 ? "deep" : nested(ind, d)
def kind(t)
  case t
  when "int", "long" then 1
  when "bool" then t.size
  when nil then 0
  else t != "void"
  end
end
def bytes(t) = t.b
def opt(a, t = "dflt") = t == a ? t.length : 0
2.times do
  p reads("  ", 1), nested("x", 3), kind("int"), kind("bool"), kind("void"), kind("other"), opt("dflt"), opt("a", "a")
  p bytes("lit").frozen?, "lit".b.frozen?, "lit".to_sym, "abc".delete_suffix("c"), "a b".partition(" ")
end
# each of these shows whether the String is a new one
def back(x) = x
def back_if(x, y)
  z = x
  z = y if y
  z
end
def change(x) = x << "!"
def change_in(x) = change(x)
def froz(x) = x.frozen?
def id(x) = x.object_id
def keep(x) = @kept = x
def item(x) = [x, 1]
def key(x) = { x => 1 }
def blk(x) = [1].map { x << "+" }
def lam(x) = -> { x }
def yields(x) = yield(x)
def kw(a:) = a << "k"
def rest(*a) = a[0] << "r"
def send_it(x) = x.__send__(:<<, "s")
def res(x)
  raise "e" if x == "a"
  x
rescue RuntimeError
  x << "?"
end
def multi(x)
  a, b = x
  a << "m"
  [a, b]
end
def loops(x)
  y = "1"
  3.times { y += "" }
  i = 0
  while i < 2
    y << "n" if i == 1
    y = x if i == 0
    i += 1
  end
  y
end
def idx(h, x) = h[x]
2.times do
  p back("a") << "b", back_if("a", nil) << "c", back_if("a", "q") << "c", change("a"), change_in("a"), froz("a")
  p keep("a") << "k", item("a")[0] << "i", key("a").keys[0], blk("a"), lam("a").call << "l", yields("a") { |v| v << "y" }
  p kw(a: "a"), rest("a"), send_it("a"), res("a"), res("b") << "2", multi("a"), loops("a")
end
ids = []
2.times { ids << back("same") }
p ids[0].equal?(ids[1]), ids.map(&:frozen?)
seen = Hash.new { |h, k| h[k.dup << "d"] = k }
2.times { p idx(seen, "miss") << "x" }
p seen.size
class Taker
  def take(x) = x.size
end
class Eater < Taker
  def take(x) = x << "eaten"
end
def give(t) = t.take("food")
p give(Taker.new), give(Eater.new), give(Eater.new)
class Odd
  def ==(o) = o << "odd"
end
def cmp(a, x) = a == x
p cmp(1, "lit"), cmp(Odd.new, "lit"), cmp(Odd.new, "lit")
