class P < BasicObject
  def initialize(t) = @t = t
  def method_missing(n, *a, &b) = @t.__send__(n, *a, &b)
  def respond_to_missing?(n, ip = false) = true
end
class Q < P
  def extra = "extra:#{size}:#{first}"
  def twice = map { |x| x * 2 }
  def named = self.class
end
q = Q.new([3, 1, 2])
[q.extra, q.twice, q.named]
