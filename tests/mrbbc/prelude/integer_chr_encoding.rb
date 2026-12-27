# Integer#chr with an encoding
p 0x2E.chr(Encoding::UTF_8), 0x3002.chr(Encoding::UTF_8).bytes, 0x3002.chr("UTF-8") == "\u3002", 65.chr("ASCII-8BIT").encoding
p 255.chr.encoding, 65.chr.encoding, 255.chr(Encoding::BINARY).bytes, 65.chr(Encoding::US_ASCII).encoding
[[256, []], [0x110000, ["UTF-8"]], [-1, []], [0xD800, ["UTF-8"]], [128, ["US-ASCII"]]].each do |n, a|
  p n.chr(*a)
rescue RangeError => e
  puts e.message
end
begin; 300.chr("ASCII-8BIT"); rescue RangeError => e; p e.class; end  # (the message differs between patch releases of 4.0)
# a rescue ends the call of the builtin that raised: the next chr of another receiver is the method again
[[256, []], [0x110000, ["UTF-8"]]].each do |n, a|
  p n.chr(*a)
rescue RangeError => e
  puts e.message
end
p [65, 0x3042].map { |c| c.chr(Encoding::UTF_8).bytes }
