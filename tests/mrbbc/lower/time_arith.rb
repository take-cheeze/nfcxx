# Time arithmetic, comparison, rounding and zone conversions (CRuby 4.0's values)
t = Time.at(1700000000, 123456789, :nsec, in: "UTC")
u = Time.utc(2000, 1, 1, 0, 0, 0)
o = Time.at(1700000000, in: "+09:00")
a = [t + 1, t - 1, t + 0.5, t - 0.25, t + 86400 * 365, t - t, t - o, o - t, u - t, (t - u).class, (t + 1.1).nsec, (t + 1.1).to_i, (t - 0.1).usec, Time.at(1.1, in: "UTC") - 1.1]
b = [t <=> o, o <=> t, t <=> t + 0, t <=> 1, t == o, t == t + 0, t == 1, t != o, t < o, t > o, t <= t, t >= o, t.eql?(t + 0), t.eql?(o), t.eql?(1.0), t.hash == (t + 0).hash, Time.at(1.1) > Time.at(1, 100000000, :nsec), Time.at(1.1) == Time.at(1.1)]
c = [t.between?(u, o), u.between?(t, o), [o, t, u].sort, [o, t, u].max, [o, t, u].min, [t, o, u].sort { |x, y| y <=> x }, { t => 1 }[t + 0], { t => 1 }.key?(o), [t, t + 0, o].uniq.size]
d = [t.round, t.round(3), t.round(5), t.round(9), t.round(12), t.floor, t.floor(2), t.floor(8), t.ceil, t.ceil(1), t.ceil(7), t.ceil(9), Time.at(1, 500000000, :nsec, in: "UTC").round, Time.at(1, 499999999, :nsec, in: "UTC").round]
e = [Time.at(1.75, in: "UTC").round(1), Time.at(1.1, in: "UTC").floor(3), Time.at(1.1, in: "UTC").ceil(3), Time.at(1.1, in: "UTC").round, Time.at(-1.5, in: "UTC").round, t.round(1.5), o.round, o.floor(1).utc_offset]
x = Time.utc(2000, 1, 1, 12)
y = x.getlocal("+05:30")
z = x.dup
z.localtime("-08:00")
w = x.getutc
f = [x, y, z, w, x.utc?, y.utc?, z.utc_offset, x.equal?(z), y.getutc, y.getgm.utc?, z.utc, z.utc?, z.gmtime.equal?(z), o.getlocal("UTC").utc?, o.getlocal(-3600), o.getlocal("Z")]
h = [1.eql?(1), 1.eql?(1.0), "a".eql?("a"), [1, [2]].eql?([1, [2]]), nil.eql?(false), :a.eql?(:a)]
g = [t.frozen?, t.dup.utc?, t.clone == t, t.freeze.frozen?, t.clone.frozen?, t.dup.frozen?, (t + 1).frozen?, t.to_s.encoding, t.inspect.encoding, t.iso8601.encoding, t.strftime("%Y").encoding, t.is_a?(Time), Time === t, t.instance_of?(Time), t.respond_to?(:strftime), t.respond_to?(:year), t.respond_to?(:no_such_method)]
[a, b, c, d, e, f, g, h]
