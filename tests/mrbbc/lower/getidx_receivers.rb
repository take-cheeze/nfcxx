# x[i] by the kind of x (mrbbc_getidx tests a Hash first, then an Array and a String): Hashes with a default, a default proc, few and
# many keys and of a subclass, Strings, and receivers with a [] of their own or none.
class MyHash < Hash
  def [](k) = [:mine, k]
end
class PlainHash < Hash
end
class MyStr < String
  def [](i) = [:str, i]
end
class Own
  def [](i) = [:own, i]
  def self.[](i) = [:cls, i]
end
def at(x, i) = x[i]
def err
  yield
rescue NoMethodError, TypeError => e
  e.class
end
few = {1 => :one, "k" => :str, nil => :nil, sym: 2, 1.5 => :flt, [1, 2] => :ary}
many = {}
40.times { |i| many[i] = i * i; many["s#{i}"] = i; many[[i]] = -i }
dflt = Hash.new(7)
calls = []
pr = Hash.new { |h, k| calls << k; h[k] = k.to_s }
mine = MyHash.new
plain = PlainHash.new
plain[3] = :three
r = [1, "k", nil, :sym, 1.5, [1, 2], 2, "z"].map { |k| at(few, k) }
r << [0, 39, 40, -1, "s7", "s40", [5], [50], nil, 2**70].map { |k| at(many, k) }
r << at(dflt, 1) << at(pr, 5) << at(pr, 5) << calls << at(mine, 1) << at(plain, 3) << at(plain, 4)
r << [0, 2, -1, 3, -4].map { |i| at("abc", i) } << at(MyStr.new("abc"), 0) << [0, 1, -1, 2].map { |i| at([8, 9], i) }
r << at(Own.new, 1) << at(Own, 2) << at("hello", "ell") << err { at(nil, 0) } << err { at(true, 0) }
r
