# Time#strftime: CRuby's directives, flags and widths (strftime.c), iso8601/xmlschema and to_s/inspect at offsets
t = Time.at(1700000000, 123456789, :nsec, in: "UTC")
o = Time.at(1700000000, 5, :usec, in: "-00:30")
s = Time.at(0, in: "+09:30:15")
f1 = "%Y-%m-%d %H:%M:%S.%L %N %3N %6N %12N %z %:z %::z %:::z %Z %a %A %b %B %h %j %e %I %l %p %P %s %%"
f2 = "%-d %03d %10A %-10A %^a %^B %#b %#p %#P %^p %#Z %C %y %u %w %U %W %G %g %V %D %F %T %R %r %c %x %X %v|%n|%t|%k|%-m|%_m|%010N"
f3 = "%+ %Q %Ey %EY %Od %OH %Ez %Oq %5% %-% %_5d %-5d %05e %_3j %^10b %#10Z %10z %-z %_z %_10z %-10z %010z %:10z %::z %3:z %:x"
a = [t.strftime(f1), t.strftime(f2), t.strftime(f3), o.strftime(f1), o.strftime(f3), s.strftime("%z %:z %::z %:::z %Z|")]
b = [Time.at(0, in: "+01:00").strftime("%:::z %Z|"), Time.at(0, in: "-01:30").strftime("%:::z %_:z %-:z"), t.strftime(""), t.strftime("no directives"), t.strftime("%:"), t.strftime("%-:z"), t.strftime("%E %O %Ex %::y %::::z %:::::z a%:b %10Q")]
w = [Time.utc(2020, 12, 31), Time.utc(2021, 1, 1), Time.utc(2021, 1, 3), Time.utc(2021, 1, 4), Time.utc(2024, 12, 30), Time.utc(2027, 1, 1), Time.utc(2026, 12, 31), Time.utc(2015, 12, 31), Time.utc(2016, 1, 1)].map { |x| x.strftime("%F %a %G-%V %g %U %W %u %w %j") }
y = [Time.utc(-1, 3, 4).strftime("%Y %C %y %G %F"), Time.utc(5).strftime("%Y %C %y %4Y %-Y %_Y"), Time.utc(12345).strftime("%Y %C"), Time.utc(2000, 1, 1, 0).strftime("%I %l %p"), Time.utc(2000, 1, 1, 12).strftime("%I %l %p"), Time.utc(2000, 1, 1, 13).strftime("%I %l %r")]
x = [t.iso8601, t.iso8601(3), t.xmlschema(9), t.xmlschema(12), t.iso8601(-1), o.iso8601, o.iso8601(2), s.xmlschema, Time.utc(-1).iso8601, Time.utc(12345).iso8601, Time.at(1.1, in: "UTC").iso8601(20)]
z = [o.to_s, o.inspect, s.to_s, s.inspect, Time.at(0, in: "-00:00:30").inspect, Time.at(0, 1, :nsec, in: "UTC").inspect, Time.at(0, 1, :millisecond, in: "+01:00").inspect, t.strftime("%s"), Time.at(-1.5, in: "UTC").strftime("%s %L")]
[a, b, w, y, x, z]
