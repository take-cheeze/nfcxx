# Set#compare_by_identity
s = Set.new.compare_by_identity
a = +"x"; b = +"x"
s.add(a); s.add(b); s.add(a)
p s.size, s.include?(a), s.include?(+"x"), s.compare_by_identity?, Set.new.compare_by_identity?
s.delete(a)
p s.size, s.include?(b)
