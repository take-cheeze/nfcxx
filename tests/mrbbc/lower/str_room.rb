# STR_ROOM: the String that an interpolation or a sum appends to has room for its pieces, a guess that only its speed shows.
def two(a, b) = "[#{a}|#{b}]"
puts two("", ""), two(1, :b), two("x" * 60, nil), two("y" * 200, "z" * 300), two(two(1, 2), two(3, 4))
puts two("x" * 23, "y" * 24), two("x" * 100, "y" * 23), two("x" * 101, "y" * 23), two("x" * 124, ""), two("x" * 125, "")
def sum(a, b) = "<" + a + ", " + b + ">"
puts sum("p", "q"), sum("p" * 90, "q" * 90)
def cond(a) = "#{a ? "yes" * a : "no"}#{"!" * 3 if a}."
puts cond(1), cond(50), cond(nil)
# a piece that a later piece changes was appended as it was
class Log
  def initialize(s) = @s = s
  def to_s
    @s << "+"
    "L"
  end
end
s = +"s"
puts "#{s}#{Log.new(s)}#{s}#{Log.new(s)}#{s}"
# a new String each time, that is its own and can grow or shrink
r = [1, 2].map { |i| "n#{i}" }
r[0] << "w" * 200
r[1].replace("")
puts r[0], r[1].size, r[1] << "again", r[0].equal?(r[1])
t = "k#{s}"
u = t.dup
t << "t" * 130
puts t, u, t[2, 5], t.size, u.size
puts "é#{1}ü#{"ö" * 40}".size, "#{"é"}a".bytesize
class Bad
  def to_s = raise(ArgumentError, "bad")
end
def bad(x) = "a#{x}b"
begin
  bad(Bad.new)
rescue ArgumentError => e
  puts e.message
end
h = { "k#{1}" => 1 }
h["k1"]
