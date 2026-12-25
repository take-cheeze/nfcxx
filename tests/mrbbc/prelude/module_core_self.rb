# a self call in a module's method: the builtin when self is an Array, a String or a Hash, the program's method otherwise
class Q
  def size = 1
  def drop(n) = "Q#drop #{n}"
  def map = yield(7)
end
module M
  def x = size
  def rest = drop(size / 2)
  def twice = map { |v| v * 2 }
  def blk = [1].map { size }
end
class Array; include M; end
class Hash; include M; end
class Sub < Array; include M; end
class Q; include M; end
class String; include M; end
class None; include M; end
p [1, 2].x, [1, 2, 3, 4].rest, [1, 2].twice, [5, 6].blk
p Sub.new([1, 2, 3]).x, { a: 1 }.x, "abc".x
p Q.new.x, Q.new.rest, Q.new.twice, Q.new.blk
begin
  None.new.x
rescue NameError => e
  p e.is_a?(NameError)
end
