r = []
r << [:a, :b, :c].zip(1..4) << [:a, :b, :c].zip(0...2) << [1, 2].zip({ x: 1, y: 2 }, [9]) << [].zip(1..3)
members = [:x, :y]
start = 0
r << Hash[members.zip(start..members.count + start)]
got = []
[1, 2].zip([3, 4], 5..6) { |t| got << t }
r << got
r
