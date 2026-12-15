r = "a".."e"
x = "a"..."e"
out = []
r.each { |s| out << s }
[r.to_a, x.to_a, out, r === "c", r === "z", r.include?("b"), r.cover?("bb"), x.include?("e"), r.first, r.last,
 r.first(2), r.min, r.max, r.size, r.inspect, x.inspect, r.map(&:upcase), r.select { |s| s > "b" },
 ("y".."ab").to_a, ("A".."Z").to_a.join.size, r == ("a".."e"), r.count, r.step(2).to_a, r.begin, r.end,
 r.exclude_end?, r.to_s, (1.5..2.5).include?(2), (1.5..2.5) === 3, ("a".."e").each_with_index.map { |s, i| "#{s}#{i}" }]
