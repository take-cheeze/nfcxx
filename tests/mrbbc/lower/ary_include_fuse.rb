# ARY_INCLUDE: a literal array that is only asked `include?` is not made (ary_fuse's inc kind, mrbbc_vals_include), and one
# of String literals makes no String either (mrbbc_strs_include on the literals' packed table). The argument one MOVE away
# and worked out by other instructions; items of every literal kind, registers and objects whose == is the program's; the
# argument of another class than the items, a rest parameter and a Float; in loops, blocks, a rescue and the main program.
class Pt
  attr_reader :x, :seen
  def initialize(x) = (@x = x; @seen = 0)
  def ==(o)
    @seen += 1
    o.is_a?(Pt) && o.x == @x
  end
end
class Name
  def initialize(s) = @s = s
  def to_s = @s
  def ==(o) = raise("Name#== ran")
end
def words(x) = %w[alpha beta gamma].include?(x)
def one(x) = ["only"].include?(x)
def empty_word(x) = ["", "a"].include?(x)
def syms(x) = [:a, :b, :c].include?(x)
def mixed(x) = [:a, "b", 3, nil, true, 2.5].include?(x)
def regs(a, b, x) = [a, b].include?(x)
def far_words(x) = %w[alpha beta].include?(x.to_s)
def far_index(a, i) = %w[x yy zzz].include?(a[i])
def far_regs(a, b, x) = [a, b, :k].include?(x.to_s.to_sym)
def far_calc(a, x) = [a, a + 1, a + 2].include?(x * 2 + 1)
def bytes(x) = ["a\0b", "\xff\xfe", "tab\t"].include?(x)
def long_word(x) = ["short", "wwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwww"].include?(x)
def dup_words(x) = %w[a a b].include?(x)
def nested(x, y) = [%w[a b].include?(x), %w[c d].include?(y)].include?(true)
def chain(x) = %w[a b].include?(x) || %w[c d].include?(x) ? 1 : 0
def in_loop(list)
  n = 0
  i = 0
  while i < list.size
    n += 1 if %w[if unless while until].include?(list[i])
    n += 10 if [:if, :unless].include?(list[i])
    i += 1
  end
  n
end
def in_block(list) = list.select { |w| %w[b c].include?(w) }
def in_rescue(x)
  %w[a b].include?(x.fetch(0))
rescue IndexError
  :rescued
end
def keeps(x)
  w = %w[a b]
  [w.include?(x), w.size]
end
def objs(p, q, x)
  r = [p, q].include?(x)
  [r, p.seen, q.seen]
end
def rest_whole(*r) = [[1], [1, 2]].include?(r)
def rest_item(*r) = [r.size, 9].include?(r[0])
def lists(x) = [[1, 2]].include?([x, 2])
def float_arg(x) = [1.5, 3].include?(x * 1.5)
long = "w" * 300
r = [
  words("beta"), words("delta"), words(:beta), words(nil), words(""), words("alph"), words("gammas"),
  one("only"), one("onl"), empty_word(""), empty_word("b"),
  syms(:b), syms(:d), syms("a"), syms(nil),
  mixed(:a), mixed("b"), mixed(3), mixed(3.0), mixed(nil), mixed(true), mixed(false), mixed(2.5), mixed("3"),
  regs(1, 2, 2), regs("a", :a, "a"), regs("a", :a, :b), regs(nil, false, false), regs(1.0, 2, 1),
  far_words(:alpha), far_words("gamma"), far_words(Name.new("beta")), far_words(nil),
  far_index(%w[x q zzz], 0), far_index(%w[x q zzz], 1), far_index(%w[x q zzz], 2), far_index([1], 0), far_index([], 3),
  far_regs(:a, :b, "k"), far_regs(:a, :b, "b"), far_regs(:a, :b, "c"),
  far_calc(5, 3), far_calc(5, 2), far_calc(5.0, 3),
  bytes("a\0b"), bytes("a\0c"), bytes("\xff\xfe"), bytes("tab\t"), bytes("a"),
  long_word(long), long_word(long + "w"), long_word("short"),
  dup_words("a"), dup_words("c"),
  nested("a", "z"), nested("z", "z"), chain("d"), chain("e"),
  in_loop(["if", :if, "x", :unless, "until", nil, 3]),
  in_block(%w[a b c d b]),
  in_rescue(["b"]), in_rescue([]), in_rescue(["z"]),
  keeps("b"),
  objs(Pt.new(1), Pt.new(2), Pt.new(2)), objs(Pt.new(1), Pt.new(2), Pt.new(1)), objs(Pt.new(1), Pt.new(2), 2),
  %w[m n].include?("n"), [:m, 1].include?(1), %w[m n].include?(long[0]), %w[m w].include?(long[0]),
  words(Name.new("beta")), [Name.new("a")].size,
  rest_whole(1, 2), rest_whole(2), rest_whole, rest_item(2, 5), rest_item(9), rest_item(3), lists(1), lists(2),
  float_arg(1.0), float_arg(2), float_arg(3.0)
]
r
