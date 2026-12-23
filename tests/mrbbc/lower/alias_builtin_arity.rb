# An alias of a builtin method takes the builtin's arguments: respond_to? with include_all, fetch with a default, the
# two-argument [] and start_with? of two prefixes, next to the forms of no argument and of one.
class AbaK
  alias can? respond_to?
  alias_method :has?, :respond_to?
  def aba_pub; end
  private
  def aba_priv; end
end
class AbaH < Hash
  alias_method :has?, :key?
  alias_method :fetch_it, :fetch
  alias old_size size
end
class AbaA < Array
  alias_method :fetch_it, :fetch
  alias_method :at2, :[]
end
class String
  alias_method :aba_sw?, :start_with?
  alias_method :aba_at, :[]
end
k = AbaK.new
h = AbaH.new
h[:a] = 1
a = AbaA.new
a << 5 << 6 << 7
miss = begin
  h.fetch_it(:zz)
rescue KeyError => e
  e.class
end
r = [[k.can?(:aba_pub), k.can?(:aba_pub, true), k.can?(:nope, true), k.can?(:aba_priv), k.can?(:aba_priv, true),
  k.has?(:aba_priv, false), k.has?(:aba_priv, true)],
 [h.has?(:a), h.has?(:b), h.fetch_it(:a), h.fetch_it(:zz, 9), h.old_size, miss],
 [a.fetch_it(0), a.fetch_it(9, :d), a.at2(1), a.at2(1, 2)],
 ["abc".aba_sw?("a"), "abc".aba_sw?("x", "a"), "abcdef".aba_at(1), "abcdef".aba_at(1, 3)]]
r
