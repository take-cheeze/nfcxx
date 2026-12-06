# Times in a Set, uniq and Hash keys: equal instants hash and compare alike (CRuby 4.0's values)
a = Time.at(100, in: "UTC")
b = Time.at(100, in: "UTC")
c = Time.at(200, in: "UTC")
h = { a => 1 }
[Set[a, b, c].size, Set[a].hash == Set[b].hash, Set[a] == Set[b], [a, b, c].uniq.size, h[b], Set[a].include?(b)]
