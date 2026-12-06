# Ruby 4.0's core Set: construction, membership by eql? and hash, the operators in CRuby's order, and inspect
r = []
s = Set.new
r << s << s.empty? << s.size
s << 1 << 2 << 1.0 << 2
r << s << s.size << s.include?(1) << s.include?(1.0) << s.include?(3) << s.member?(2) << (s === 2)
r << Set[3, 1, 2] << Set[] << Set[:a] << Set["x", nil, false, [1, 2]]
r << Set.new([3, 3, 1]) << Set.new(nil) << Set.new(1..4) << Set.new({ a: 1 }) << Set.new([1, 2]) { |x| x * 10 }
r << [3, 1, 3].to_set << (1..3).to_set << { b: 2 }.to_set << Set[1].to_set
t = Set[1, 2]
r << t.add(3) << t.add?(3) << t.add?(4) << t.delete(1) << t.delete?(9) << t.delete?(2) << t
r << (Set[1, 2] | Set[2, 3]) << (Set[1, 2] | [4]) << (Set[1] + [2]) << Set[1].union([5])
r << (Set[3, 2, 1] & Set[1, 3]) << (Set[3, 1] & Set[1, 2, 3, 4]) << (Set[1, 2] & Set[2, 1]) << (Set[4, 3, 2, 1] & [1, 2, 9])
r << Set[1].intersection([1])
r << (Set[1, 2, 3] - [2]) << Set[1, 2].difference(Set[1]) << (Set[3, 1, 2] ^ Set[2, 5]) << (Set[1, 2] ^ [2, 2, 3])
r << Set[1].subset?(Set[1, 2]) << Set[1, 2].superset?(Set[2]) << (Set[1] <= Set[1]) << (Set[1] < Set[1])
r << (Set[1, 2] >= Set[1]) << (Set[1, 2] > Set[1, 2]) << Set[1].proper_subset?(Set[1, 2]) << Set[1].proper_superset?(Set[])
r << Set[1, 2].disjoint?([3]) << Set[1, 2].disjoint?(Set[2]) << Set[1].intersect?([1]) << Set[1].intersect?(Set[5])
r << (Set[1] <=> Set[1, 2]) << (Set[1, 2] <=> Set[1]) << (Set[1] <=> Set[1]) << (Set[1] <=> Set[2]) << (Set[1] <=> [1])
r << (Set[1, 2] == Set[2, 1]) << (Set[1] == Set[1.0]) << (Set[1] == [1]) << (Set[1] != Set[2])
r << Set[1, 2].eql?(Set[2, 1]) << (Set[1, 2].hash == Set[2, 1].hash) << Set[1].eql?([1])
h = { Set[1, 2] => :a }
r << h[Set[2, 1]] << h[Set[1]] << Set[Set[1], Set[1]].size
m = Set[1]
r << m.merge([2, 3]) << m.merge(Set[4], [5]) << m.subtract([1, 5]) << m
d = m.dup
d << 9
r << m << d << m.frozen? << m.freeze.frozen? << m.dup.frozen? << m.clone.frozen?
r << Set[1, 2].inspect << Set[1, 2].to_s << "#{Set[:a]}" << Set[Set[]].inspect << Set[1].class << Set[1].is_a?(Set)
e = Set[]
e << e
r << e.inspect << Set[1, 2].to_a << Set[2, 1].sort << Set[1, 2].clear
r
