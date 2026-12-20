# A closed program that needs several native extensions at once, as ActiveRecord's boot does: the requires and the calls of
# ActiveSupport's date and time core extensions, its digests, the cache and Gzip helpers, concurrent-ruby's processor count and
# tzinfo's scanner. Built by scripts/mrbbc-cx-ext.rb --build, run against CRuby (tests/bc2cpp/mrbbc_cx_ext.rb).
require 'date'
require 'bigdecimal'
require 'bigdecimal/util'
require 'digest'
require 'etc'
require 'zlib'
require 'strscan'

def show(label)
  value = yield
  puts "#{label}: #{value.is_a?(String) ? value.b.inspect : value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}"
end

# ActiveSupport::Digest.hexdigest, Digest::UUID.uuid_v5 and the cache key helpers
show('sha1 uuid v5') do
  ns = ['6ba7b8109dad11d180b400c04fd430c8'].pack('H*')
  h = Digest::SHA1.new
  h.update(ns)
  h.update('www.example.com')
  bytes = h.digest[0, 16].bytes
  bytes[6] = (bytes[6] & 0x0f) | 0x50
  bytes[8] = (bytes[8] & 0x3f) | 0x80
  bytes.pack('C*').unpack1('H*').then { |x| [x[0, 8], x[8, 4], x[12, 4], x[16, 4], x[20, 12]].join('-') }
end
show('sha256 hex') { Digest::SHA256.hexdigest('discourse') }
show('md5 base64') { Digest::MD5.base64digest('discourse') }

# ActiveModel::Type::Decimal / Date / DateTime, number helpers
show('decimal') { ['12.345'.to_d.round(2).to_s('F'), (BigDecimal('0.1') + BigDecimal('0.2')).to_s('F'), 3.to_d.to_s] }
show('date type cast') { [Date.parse('2024-02-29').to_s, Date.new(2024, 1, 31).next_month.to_s, (Date.new(2024, 3, 1) - Date.new(2024, 2, 1)).to_i] }
show('datetime') { dt = DateTime.new(2024, 5, 6, 7, 8, 9, '+09:00'); [dt.iso8601, dt.new_offset(0).to_s, dt.strftime('%F %T %z')] }
show('date iso week') { d = Date.new(2024, 12, 30); [d.cwyear, d.cweek, d.cwday] }

# ActiveSupport::Gzip, cache compression, index name crc32
show('gzip') { Zlib.gunzip(Zlib.gzip('x' * 1000)).bytesize }
show('crc32 index name') { Zlib.crc32('index_users_on_email').to_s(16) }
show('deflate') { Zlib::Inflate.inflate(Zlib::Deflate.deflate('cache entry ' * 50)).bytesize }

# concurrent-ruby's processor counter, tmpdir
show('etc') { [Etc.nprocessors > 0, Etc.systmpdir, Etc.getpwuid(0).name] }

# tzinfo's POSIX time zone parser
show('strscan') do
  s = StringScanner.new('EST5EDT,M3.2.0,M11.1.0')
  [s.scan(/[A-Z]+/), s.scan(/\d+/), s.scan(/[A-Z]+/), s.skip(/,/), s.scan(/M\d+\.\d+\.\d+/), s.eos?]
end
