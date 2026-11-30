class CustomBytes
  def each_byte
    yield 99
  end
  def b
    "custom"
  end
end
def bytes_return
  "ab".each_byte { |byte| return "returned" if byte == 98 }
  "unreachable"
end
source = "a\0\xff".freeze
copy = source.b
numbers = []
returned = copy.each_byte { |byte| numbers << byte; "allocated".dup }
growing = "a"
grown = []
growing.each_byte { |byte| grown << byte; growing << "b" if byte == 97 }
shrinking = "abc"
shrunk = []
shrinking.each_byte { |byte| shrunk << byte; shrinking.chop! }
changed = "ab"
changes = []
changed.each_byte { |byte| changes << byte; changed.setbyte(1, 99) if byte == 97 }
stopped = "ab".each_byte { |byte| break "stopped" if byte == 98 }
result = [numbers, returned.equal?(copy), source.equal?(copy), copy.frozen?, grown, shrunk, changes, stopped, bytes_return, "".each_byte { 1 }, "ab".freeze.each_byte(&:to_s), ["x".b].map(&:b), CustomBytes.new.each_byte { |byte| byte + 1 }, CustomBytes.new.b, source.__send__(:b).bytesize]
result
