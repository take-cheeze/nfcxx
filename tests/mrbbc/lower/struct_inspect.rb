# Struct#to_s and inspect without a program method: #<struct Name member=value, ...> (the pinned mruby has no Struct).
Str = Struct.new(:raw)
P = Struct.new(:a, :b)
h = { Str.new("\"x\"").to_s => 1 }
[h, P.new(1, [2, "s"]).inspect, "#{P.new(nil, :k)}", Str.new(Str.new(3)).to_s]
