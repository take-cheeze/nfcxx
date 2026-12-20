# zlib's C extension (zlib 3.2.1, unmodified, against the system's libz) lowered: crc32, adler32 and the string forms of deflate and
# inflate (ActiveSupport::Gzip, cache compression, index names)
require 'zlib'

def show(label)
  value = yield
  puts "#{label}: #{value.is_a?(String) ? value.b.inspect : value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

show('crc32') { [Zlib.crc32, Zlib.crc32('abc'), Zlib.crc32('def', Zlib.crc32('abc')), Zlib.crc32('abcdef')] }
show('adler32') { [Zlib.adler32, Zlib.adler32('abc'), Zlib.adler32('def', Zlib.adler32('abc'))] }
show('crc_table') { Zlib.crc_table.size }
show('deflate') { Zlib::Deflate.deflate('hello hello hello hello') }
show('inflate') { Zlib::Inflate.inflate(Zlib::Deflate.deflate('hello hello hello hello')) }
show('deflate levels') { [0, 1, 6, 9].map { |l| Zlib::Deflate.deflate('abc' * 50, l).bytesize } }
show('Zlib.deflate and inflate') { Zlib.inflate(Zlib.deflate('round trip ' * 20)) }
show('streaming deflate') { z = Zlib::Deflate.new; out = z.deflate('abc' * 10) + z.deflate('def' * 10, Zlib::FINISH); z.close; Zlib.inflate(out) }
show('streaming inflate') { z = Zlib::Inflate.new; out = z.inflate(Zlib.deflate('stream' * 5)); z.close; out }
show('gzip') { Zlib.gunzip(Zlib.gzip('gzip data' * 10)) }
show('data error') { Zlib.inflate('not zlib data') }
show('large') { s = (0..2000).map { |i| "line #{i}\n" }.join; Zlib.inflate(Zlib.deflate(s)).bytesize == s.bytesize }
show('constants') { [Zlib::BEST_COMPRESSION, Zlib::DEFAULT_COMPRESSION, Zlib::NO_COMPRESSION] }
