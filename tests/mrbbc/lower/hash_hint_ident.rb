# HASH_HINT: compare_by_identity compares the very keys, on a Hash that had a hint before.
h = 20.times.map { |i| ["k#{i}", i] }.to_h
h["k3"]
h.compare_by_identity
a = "k3"
b = "k3".dup
p h.key?(b), h[b]
h[b] = 1
p h[b], h.size, h["k3".dup]
h[a] = 2
r = [h[a], h[b], h.size]
p r
