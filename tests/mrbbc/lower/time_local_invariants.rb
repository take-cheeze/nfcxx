# Local time follows the process's TZ, so only what holds in every zone is printed (no zone names, offsets or clock values)
l = Time.local(2024, 1, 15, 12, 34, 56)
off = l.utc_offset
z = format("%s%02d%02d", off < 0 ? "-" : "+", off.abs / 3600, off.abs / 60 % 60)
a = [l == Time.mktime(2024, 1, 15, 12, 34, 56), l == Time.new(2024, 1, 15, 12, 34, 56), l.year, l.month, l.day, l.hour, l.min, l.sec, l.utc?, l.wday, l.yday]
b = [l.to_i - Time.utc(2024, 1, 15, 12, 34, 56).to_i == -off, l.strftime("%z") == z, l.to_s == "2024-01-15 12:34:56 #{z}", l.inspect == l.to_s, l.iso8601[0, 19], l.zone.is_a?(String), l.zone == l.strftime("%Z"), l.to_a[9] == l.zone, l.to_a[8] == l.dst?]
c = [Time.at(l.to_i) == l, Time.at(l.to_i).hour, Time.at(l.to_i).utc?, l.getutc == l, l.getutc.utc?, l.localtime.equal?(l), l.getlocal.hour, Time.local(2024).month, Time.local(2024, "feb", 30).day]
u = Time.utc(2000, 1, 1)
u.localtime
d = [u.utc?, u.utc_offset == Time.at(946684800).utc_offset, u.to_i, u.getlocal.to_i, u.getutc.hour, Time.at(0).to_i, Time.at(0, in: nil).utc? == false]
now = Time.now
m = Process.clock_gettime(Process::CLOCK_MONOTONIC, :millisecond)
e = [now.class, now.year >= 2024, Time.now - now >= 0.0, now.utc?, Time.now(in: "UTC").utc?, Time.now(in: "+09:00").utc_offset, Time.new.class, Time.new(in: "-02:00").utc_offset, now.to_f > 1.7e9, now.nsec < 1_000_000_000]
f = [m.class, Process.clock_gettime(Process::CLOCK_MONOTONIC, :millisecond) >= m, Process.clock_gettime(Process::CLOCK_MONOTONIC, :float_second).class, Process.clock_gettime(Process::CLOCK_REALTIME, :second) >= now.to_i, Process.clock_gettime(Process::CLOCK_MONOTONIC, :nanosecond).class, Process.clock_gettime(Process::CLOCK_MONOTONIC, :float_millisecond).class]
[a, b, c, d, e, f]
