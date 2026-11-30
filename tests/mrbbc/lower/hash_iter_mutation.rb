# The pinned mruby walks a to_a snapshot, unlike CRuby's live/restricted Hash iteration.
hash = { a: 1, b: 2 }
seen = []
hash.each do |key, value|
  seen << [key, value]
  hash[:b] = 30
  hash.delete(:b)
  hash[:c] = 4
end
other = { a: 1, b: 2 }
with_object = other.each_with_object([]) do |pair, memo|
  memo << pair
  other[:b] = 40
  other.delete(:a)
  other[:c] = 5
end
pair_source = { a: 1 }
changed = []
pair_source.each { |pair| pair[0] = :changed; changed << pair }
values = { a: "first", b: "second" }
values_seen = []
values.each do |key, value|
  values_seen << value
  values[:b] = "replacement".dup
end
same = { a: 1 }
same_returned = same.each_with_object(same) { |pair, memo| memo[:new] = 2 }
result = [values_seen, same_returned.equal?(same), same[:new], seen, hash[:b], hash[:c], with_object, other[:b], other[:c], changed, pair_source[:a]]
result
