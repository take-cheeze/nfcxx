# The questions that mrbbc_send0 answers up front for a String or an Array, and the same ones to other receivers: a String of
# a program's class (its to_s is a copy), a class with its own methods, and values that do not have them.
class Str < String
end
class Own
  def size = :size
  def last = :last
  def empty? = :empty
  def to_s = "own"
  def bytesize = :bytes
end
def q(x)
  r = []
  %w[size length bytesize empty? last to_s].each_with_index do |n, i|
    r << begin
      case i
      when 0 then x.size
      when 1 then x.length
      when 2 then x.bytesize
      when 3 then x.empty?
      when 4 then x.last
      else x.to_s
      end
    rescue NoMethodError
      n
    end
  end
  r
end
s = "abc"
t = s.to_s
t << "d"
u = Str.new("sub")
v = u.to_s
v << "!"
a = [1, "z"]
a.last << "y"
[q("abc"), q(""), q([1, [2]]), q([]), q({a: 1}), q(Own.new), q(nil), q(:sym), s, t.equal?(s), u.size, v, a, [nil].last.nil?, "".nil?]
