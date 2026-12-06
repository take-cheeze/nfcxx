# Time in UTC and at fixed offsets (CRuby 4.0's values; local time is time_local_invariants)
t = Time.at(1700000000, 123456789, :nsec, in: "UTC")
o = Time.at(1700000000, in: "+09:00")
n = Time.at(-1, in: "-05:30")
a = [t, t.to_s, t.inspect, t.zone, t.utc?, t.gmt?, t.utc_offset, t.gmt_offset, t.gmtoff, o, o.to_s, o.inspect, o.zone, o.utc?, o.utc_offset]
b = [t.year, t.month, t.mon, t.day, t.mday, t.hour, t.min, t.sec, t.usec, t.tv_usec, t.nsec, t.tv_nsec, t.wday, t.yday, t.to_i, t.tv_sec, t.to_f]
c = [t.to_a, o.to_a, n, n.to_a, n.utc_offset, t.tuesday?, t.monday?, t.dst?, t.isdst, t.ctime, o.asctime, Time.at(0, in: "UTC").subsec, t.class]
d = [Time.utc(2024, 2, 30), Time.utc(2023, 2, 31), Time.utc(2024, 4, 31), Time.utc(2024, 12, 31, 24), Time.utc(2024, 1, 1, 23, 59, 60)]
e = [Time.utc(2000), Time.gm(2000, "Feb", "3", "4", "5", "6"), Time.utc(2000, "dec", 1), Time.utc(2000, 1, 1, 0, 0, 1.5), Time.utc(2000, 1, 1, 0, 0, 0, 500)]
f = [Time.utc(2000, 1, 1, 0, 0, 0, 500, :ignored), Time.utc(6, 5, 4, 3, 2, 2001, nil, nil, false, nil), Time.utc(-1, 1, 1), Time.utc(5), Time.utc(12345, 6, 7)]
g = [Time.new(2024, 1, 2, 3, 4, 5, "+09:00"), Time.new(2024, 1, 2, 3, 4, 5, "UTC"), Time.new(2024, 1, 2, 3, 4, 5, in: "Z"), Time.new(2024, 1, 2, 3, 4, 5.25, in: "-08:00"), Time.new(2024, 2, 30, 0, 0, 0, "+00:00")]
h = [Time.new(2024, 1, 2, 3, 4, 5, "UTC").utc?, Time.new(2024, 1, 2, 3, 4, 5, "+00:00").utc?, Time.new(2024, 1, 2, 3, 4, 5, "+00:00").zone, Time.new(2024, 1, 2, 3, 4, 5, "-00:00").utc?]
i = [Time.at(0, in: "utc"), Time.at(0, in: "A"), Time.at(0, in: "M"), Time.at(0, in: "N"), Time.at(0, in: "Y"), Time.at(0, in: "+0930"), Time.at(0, in: "-09"), Time.at(0, in: "+09:30:15"), Time.at(0, in: "+093015"), Time.at(0, in: 3600), Time.at(0, in: -7200.0)]
j = [Time.at(1.5, in: "UTC"), Time.at(1.1, in: "UTC"), Time.at(-1.5, in: "UTC"), Time.at(-1.25, in: "UTC").usec, Time.at(0, 1500, in: "UTC"), Time.at(0, 1500, :millisecond, in: "UTC"), Time.at(0, 15, :usec, in: "UTC"), Time.at(0, 15, :microsecond, in: "UTC"), Time.at(0, 7, :nanosecond, in: "UTC"), Time.at(0, 1.5, in: "UTC")]
k = [Time.at(t), Time.at(o), Time.at(t, in: "+01:00"), Time.at(1.1, in: "UTC").nsec, Time.at(1.1, in: "UTC").to_f, Time.at(1.5, in: "UTC").to_f, Time.at(1700000000.5, in: "UTC").usec]
[a, b, c, d, e, f, g, h, i, j, k]
