# delete(key) { } keeps the Hash's index (hash_index_remove), as delete(key) does: an LRU's touch (delete, then set
# again) on a Hash large enough to have an index, with lookups of every key between the touches, keys that are not there
# (the block's value), and the order of the keys afterwards.
h = {}
200.times { |i| h["k#{i}"] = i }
out = []
miss = 0
60.times do |r|
  key = "k#{(r * 37) % 200}"
  v = h.delete(key) { miss += 1; -1 }
  h[key] = v + 1000
  gone = h.delete("none#{r}") { |k| miss += 1; k.size }
  out << gone if r % 20 == 0
  bad = 0
  200.times { |i| bad += 1 unless h["k#{i}"] % 1000 == i }
  out << bad if r % 15 == 0
end
40.times { |i| h.delete("k#{i * 5}") { 0 } }
out << h.size << miss << h.keys.first(3) << h.keys.last(3) << h["k37"] << h["k35"] << h.key?("k0") << h.key?("k1")
out.inspect
