kept = Array.new(100) { |i| "s#{i}" }
1000.times { |i| "garbage#{i}" * 4 }
r = GC.start
[r, kept.size, kept[99]]
