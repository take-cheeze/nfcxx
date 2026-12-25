# STR_ARG: a literal that is only the argument of a core method that does not keep it is the site's one String.
class Rec
  attr_reader :got
  def start_with?(x) = @got = x
  def join(x) = @got = x << "+"
  def split(x) = [x, x.frozen?]
  def index(x) = x
end
def all(s)
  [s.start_with?("ab"), s.end_with?("c"), s.index("b"), s.rindex("b"), s.split("b"), s.count("b"), s.delete("b"),
   s.delete_prefix("a"), s.delete_suffix("c")]
end
2.times { p all("abcbc") }
def nx(x) = [x.start_with?("k"), x.join("j"), x.split(","), x.index("i")]
r = Rec.new
2.times do
  v = nx(r)
  v[0] << "changed"
  v[3] << "too"
  p v
end
def tail(s) = s.split("x").map { |y| y << "." }
p tail(+"axbxc"), tail(+"q")
def jn(x) = x.join(", ")
2.times { p jn(%w[a b]), jn([1]), jn([]) }
class Eats
  def ==(o)
    o << "~"
    $ate = o
    false
  end
end
def ar(x) = [x.index("k"), x.count("k"), x.delete("k"), x.rindex("k")]
2.times { p ar([Eats.new]), $ate, $ate.frozen? }
