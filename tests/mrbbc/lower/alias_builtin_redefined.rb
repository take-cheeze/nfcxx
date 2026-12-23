# An alias of a builtin keeps the builtin when the program then defines the old name (the decorator idiom).
class K
  alias old_to_s to_s
  def to_s; "<" + old_to_s[0, 3] + ">"; end
  def initialize(v); @v = v; end
  attr_reader :v
  alias old_eq ==
  def ==(o)
    raise ArgumentError, "boom" if o.is_a?(Integer) && o.zero?
    old_eq(o) || (o.is_a?(K) && o.v == @v)
  end
  alias old_inspect inspect
  def inspect; "K!" + old_inspect[0, 3]; end
  alias old_hash hash
  def hash; old_hash; end
  alias_method :old_respond_to?, :respond_to?
  def respond_to?(n, all = false); n == :magic || old_respond_to?(n, all); end
  alias old_dup dup
  def dup; d = old_dup; d.bump; d; end
  def bump; @v += 1; end
end
class Q
  alias old_to_s to_s
  alias older_to_s old_to_s
  def old_to_s; "redefined"; end
end
class L < K
  def to_s; "L" + super; end
end
class S < String
  alias old_upcase upcase
  def upcase; old_upcase + "!"; end
  alias_method :old_size, :size
  def size; old_size + 100; end
end
class H < Hash
  alias old_get []
  def [](k); old_get(k) || :none; end
  alias old_size size
  def size; old_size * 10; end
end
class A < Array
  alias old_first first
  def first; [old_first]; end
  alias old_join join
  def join(s = "-"); "j:" + old_join(s); end
end
class String
  alias old_upcase upcase
  def upcase; old_upcase + "?"; end
end
class P
  def m; 1; end
  alias old_m m
  def m; old_m + 10; end
  class << self
    alias old_name name
    def name; "N:" + old_name; end
  end
end
o = Object.new
class << o
  alias old_inspect inspect
  def inspect; "o:" + old_inspect[0, 9]; end
end
k = K.new(3)
h = H.new
h[:a] = 1
a = A.new
a << 1
a << 2
boom = begin
  k == 0
rescue ArgumentError => e
  e.message
end
r = [k.to_s, Q.new.older_to_s[0, 3], Q.new.old_to_s, "#{k}", boom, k == k, k == K.new(3), k == 4, k.inspect, k.hash == k.hash,
 k.respond_to?(:magic), k.respond_to?(:v), k.respond_to?(:nope), k.dup.v, L.new(1).to_s, [k, k].map(&:to_s),
 S.new("ab").upcase, S.new("abc").size, h[:a], h[:b], h.size, a.first, a.join, a.join("+"), "ab".upcase, P.new.m, P.name,
 o.inspect]
r
