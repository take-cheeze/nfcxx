# date as a program requires it: `require 'date'` runs the gem's own lib/date.rb (compiled into the program, inline) and its
# `require 'date_core'` loads the real C extension (ext/date, unmodified) through the CRuby layer. No stand-ins: the runtime's own
# Rational and Comparable. Date.today and Time are not used (they are not the same at two runs).
require 'date'

def show(label)
  value = yield
  puts "#{label}: #{value.is_a?(String) ? value.b.inspect : value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

d = Date.new(2001, 2, 3)
show('version') { Date::VERSION }
show('to_s inspect') { [d.to_s, d.inspect] }
show('jd mjd') { [d.jd, d.mjd] }
show('year month day wday yday') { [d.year, d.month, d.day, d.wday, d.yday] }
show('leap?') { [Date.leap?(2000), Date.leap?(2100), Date.leap?(2001)] }
show('valid_date?') { [Date.valid_date?(2001, 2, 29), Date.valid_date?(2000, 2, 29)] }
show('arithmetic') { [(d + 30).to_s, (d - 3).to_s, (d >> 1).to_s, (d << 2).to_s, d.next_day.to_s, d.prev_month.to_s] }
show('difference') { [(Date.new(2001, 3, 1) - d), (Date.new(2001, 3, 1) - d).to_i] }
show('strftime') { d.strftime('%Y/%m/%d %a %b %j %U %A %B %e|%-d|%y') }
show('iso8601 rfc3339 httpdate rfc2822') { [d.iso8601, d.rfc3339, d.httpdate, d.rfc2822] }
show('cweek') { [d.cwyear, d.cweek, d.cwday] }
show('range') { (Date.new(2001, 2, 27)..Date.new(2001, 3, 2)).map(&:day) }
show('step') { Date.new(2001, 1, 31).step(Date.new(2001, 3, 31), 28).map(&:to_s) }
show('comparison') { [d <=> Date.new(2001, 2, 4), d == Date.new(2001, 2, 3), d < Date.new(2001, 2, 4), d.between?(Date.new(2001, 1, 1), Date.new(2001, 12, 31))] }
show('sort max') { [Date.new(2002, 1, 1), d, Date.new(2000, 5, 5)].sort.map(&:to_s) }
show('parse') { [Date.parse('2001-02-03').to_s, Date.parse('3 Feb 2001').to_s, Date.parse('Sat Aug 28 2010').to_s] }
show('strptime') { Date.strptime('03/02/2001', '%d/%m/%Y').to_s }
show('iso8601 parse') { [Date.iso8601('2001-W05-6').to_s, Date.iso8601('20010203').to_s] }
show('invalid parse') { Date.parse('not a date') }
show('invalid date') { Date.new(2001, 2, 30) }
show('_parse') { Date._parse("2001-02-03T04:05:06+07:00").to_a.map { |k, v| "#{k}=#{v}" }.sort }
show('infinite?') { [d.infinite?, Date::Infinity.new.infinite?] }
show('hash eql') { [d.hash == Date.new(2001, 2, 3).hash, d.eql?(Date.new(2001, 2, 3))] }
show('marshal-free dup') { d.dup.to_s }

dt = DateTime.new(2001, 2, 3, 4, 5, 6, '+7')
show('datetime to_s') { dt.to_s }
show('datetime parts') { [dt.hour, dt.min, dt.sec, dt.offset] }
show('datetime + 1/2 day') { (dt + Rational(1, 2)).to_s }
show('datetime parse') { DateTime.parse('2001-02-03T04:05:06.5+07:00').sec_fraction }
show('datetime strftime') { dt.strftime('%H:%M:%S %z %Z') }
show('datetime iso8601') { [dt.iso8601, dt.iso8601(3), dt.rfc3339] }
show('datetime new_offset') { dt.new_offset('-05:00').to_s }
show('to_date') { dt.to_date.to_s }
show('to_datetime') { d.to_datetime.to_s }
