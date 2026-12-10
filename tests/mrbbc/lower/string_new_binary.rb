plain = String.new
sized = String.new(capacity: 64)
copied = String.new('x')
tagged = String.new(encoding: 'UTF-8')
retagged = String.new('y'.b, encoding: Encoding::US_ASCII)
buf = String.new << [200].pack('C') << "\x82\xa0".b
buf2 = String.new(capacity: 4)
buf2 << 'ab' << [255].pack('C')
[plain.encoding.to_s, sized.encoding.to_s, copied.encoding.to_s, tagged.encoding.to_s, retagged.encoding.to_s,
 buf.encoding.to_s, buf.bytes, buf2.encoding.to_s, buf2.bytes]
