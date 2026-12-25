# ruby2_keywords methods pass a flagged Hash on as keywords
class T
  def g(a, k: 0) = [a, k]
  def h(*a, **o) = [a, o]
  def i(*a) = a
  def f(*args) = g(*args)
  ruby2_keywords :f
  def fh(*args) = h(*args)
  ruby2_keywords :fh
  ruby2_keywords def fs(name, *args, &b) = __send__(name, *args, &b)
  def plain(*args) = h(*args)
  def keep(*args) = @x = args
  ruby2_keywords :keep
  def later = h(*@x)
  def method_missing(n, *args) = n == :mm ? h(*args) : super
  ruby2_keywords :method_missing
  def respond_to_missing?(n, p = false) = true
end
t = T.new
def tt = p(yield)
tt { t.f(1, k: 2) }
tt { t.fh(1, z: 2) }
tt { t.fh(1, {z: 2}) }
tt { t.fs(:h, 1, z: 3) }
tt { t.fs(:i, 1, z: 3) }
tt { t.plain(1, z: 3) }
tt { t.keep(1, z: 4); t.later }
tt { t.mm(1, z: 5) }
l = lambda { |*a| t.h(*a) }.ruby2_keywords
tt { l.call(1, q: 1) }
tt { t.fh(1, **{}) }
class T
  def h(*a, **o) = [a, o]
  def keep(*args) = @x = args
  ruby2_keywords :keep
  def later = h(*@x)
  def later2 = Hash.ruby2_keywords_hash?(@x.last)
end
t = T.new
t.keep(1, z: 4)
p t.later2
p t.later
