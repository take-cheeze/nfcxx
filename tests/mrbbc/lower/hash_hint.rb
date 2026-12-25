# HASH_HINT: a Hash with an index looks where the last lookup found its key first, and a store after a missed lookup places its
# key with the code the lookup had. Keys that move, leave, come back or change how they compare must still be found.
def fill(n) = n.times.map { |i| ["k#{i}", i] }.to_h
def look(h, *ks) = ks.map { |k| [h.key?(k), h[k], h.fetch(k, :no)] }
h = fill(20)
p look(h, "k3", "k3", "k19", "k20", "k0")
# the hinted key leaves, and the ones after it move down
h["k5"]
h.delete("k5")
p look(h, "k5", "k6", "k4"), h.size
h["k5"] = :back
p look(h, "k5"), h.keys.last
h["k19"]
h.delete("k19")
p look(h, "k19", "k18"), h.size
# the hint past the end, and a Hash below the size of an index
h["k5"]
h.delete_if { |k, _| k > "k13" }
p look(h, "k5", "k0", "k13", "k14"), h.size
h.clear
p look(h, "k0"), h
# growth through the sizes of the index, with a lookup before each store
g = {}
300.times { |i| g[i * 7 % 311] ||= i }
p g.size, g[7], g[14], g[310], g.key?(311), (0...311).count { |i| g.key?(i) }
s = {}
200.times { |i| s["n#{i % 90}"] = (s["n#{i % 90}"] || 0) + i }
p s.size, s["n0"], s["n89"], s["n90"]
# a String key is looked up by its bytes, and kept apart from the program's String
key = +"abc"
s[key] = 1
key << "d"
p s["abc"], s["abcd"], s[key], s.keys.last
s[key] = 2
p s["abcd"], s["abc"], s.size
# Integers, Symbols, Floats and other keys in one Hash
m = {}
20.times { |i| m[i] = :int }
m[1.0] = :flt
m[:a] = :sym
m["a"] = :str
m[[1, "x"]] = :ary
m[nil] = :nil
p m[1], m[1], m[1.0], m[1.0], m[:a], m["a"], m[[1, "x"]], m[[1, "x"]], m[nil], m[[1]], m[2.0]
nan = 0.0 / 0.0
m[nan] = 1
p m.size
# defaults
d = Hash.new { |x, k| x[k] = k.to_s * 2 }
30.times { |i| d[i] }
p d.size, d[3], d[3], d[99], d.size, d.key?(98)
z = Hash.new(0)
"the quick brown fox jumps over the lazy dog again".each_char { |c| z[c] += 1 }
p z["o"], z["o"], z["!"], z.size
# copies and merges have their own
a = fill(18)
a["k17"]
b = a.dup
b.delete("k17")
a["k18"] = 18
p a["k17"], b["k17"], a["k18"], b["k18"], b.merge(a)["k17"], a.size, b.size
# lookups and stores while the Hash is walked
w = fill(17)
w.each { |k, v| w[k] = w[k] + v if w.key?(k) }
p w["k16"], w["k2"], w.values.sum
p w.shift, w["k0"], w["k1"], w.reject { |k, _| k == "k1" }["k1"], w["k16"]
