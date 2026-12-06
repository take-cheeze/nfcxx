a = Time.at(100, in: "UTC")
b = Time.at(100, in: "UTC")
c = Time.at(200, in: "UTC")
s = Set[a, b, c]
p s.size
p Set[a].hash == Set[b].hash
p [a, b, c].uniq.size
p({ a => 1 }[b])
