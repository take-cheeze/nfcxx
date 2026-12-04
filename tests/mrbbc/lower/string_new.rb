source = "a\0\xff".b.freeze
copy = String.new(source)
copy.setbyte(0, 98)
empty = String.new
empty << 'x'
result = [copy.bytes, source.bytes, copy.frozen?, empty,
 String.new(source).object_id != source.object_id, String.new('')]

result
