# A Hash that compares by identity, past the size at which lookups go by an index: equal keys that are other objects are other
# keys, a deleted key leaves the others in place, and an Integer or a Symbol is the object it is.
hii_h = {}.compare_by_identity
hii_keys = Array.new(60) { |i| "k" + (i % 5).to_s }
hii_keys.each_with_index { |k, i| hii_h[k] = i }
hii_out = [hii_h.size, hii_h["k1"], hii_keys.map { |k| hii_h[k] }.sum]
hii_h[hii_keys[7]] = 1000
hii_out << hii_h.size << hii_h[hii_keys[7]] << hii_h[hii_keys[2]]
10.times { |i| hii_h.delete(hii_keys[i * 3]) }
hii_out << hii_h.size << hii_h[hii_keys[3]] << hii_h[hii_keys[4]] << hii_h[hii_keys[59]]
40.times { |i| hii_h[i] = -i; hii_h[:a] = i; hii_h[nil] = i }
hii_out << hii_h.size << hii_h[39] << hii_h[:a] << hii_h[nil] << hii_h[40]
hii_a = [1, 2]
hii_h[hii_a] = :first
hii_a << 3
hii_out << hii_h[hii_a] << hii_h[[1, 2, 3]] << hii_h.key?(hii_a) << hii_h.key?(true)
hii_late = {}
40.times { |i| hii_late["s" + i.to_s] = i }
hii_out << hii_late["s7"]
hii_late.compare_by_identity
hii_out << hii_late["s" + 7.to_s] << hii_late.size << hii_late[hii_late.keys[8]]
hii_flags = {}.compare_by_identity
30.times { |i| hii_flags[i] = i; hii_flags[nil] = i; hii_flags[i > 3] = i; hii_flags[i < 40] = -i }
hii_out << hii_flags.size << hii_flags[nil] << hii_flags[true] << hii_flags[false]
hii_out
