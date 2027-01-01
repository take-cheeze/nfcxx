# WORD_STORE_CALL: a self call of a method that is one WORD_STORE of its parameters stores the word where the call is, and
# makes the call when the store does not take it (a frozen or a text String, a place outside, a Bignum, what is no Integer).
# A class whose subclass has a put of its own, and a put that is more than the store, take the call as before.
class Writer
  def put32(out, at, v) = out.bytesplice(at, 4, [v].pack("V"))
  def put64(out, at, v) = out.bytesplice(at, 8, [v].pack("Q<"))
  def turned(v, out, at) = out.bytesplice(at, 4, [v].pack("l<"))
  def counted(out, at, v)
    @count = (@count || 0) + 1
    out.bytesplice(at, 4, [v].pack("V"))
  end
  def err
    yield
  rescue => e
    e.class.to_s
  end
  def run
    r = []
    buf = "\0".b * 16
    [0, 12, 13, -4, -17, 16].each { |at| r << err { put32(buf, at, 0x01020304).bytes } }
    [1, -1, 0xffffffff, 0x100000000, 1 << 62, -(1 << 63)].each { |v| r << put32(buf, 2, v).bytes << put64(buf, 5, v).bytes << turned(v, buf, 0).bytes }
    r << err { put64(buf, 0, (1 << 64) - 1).bytes } << err { put32(buf, 0, 1 << 70) } << err { put32(buf, 0, nil) } << err { put32(buf, 0, 2.9).bytes }
    r << put32("text here" + "", 1, 0x41424344) << err { put32("abcdefgh".b.freeze, 0, 1) } << err { put32(nil, 0, 1) } << err { put32(buf, nil, 1) }
    r << put32(buf, 0, 7).equal?(buf) << counted(buf, 4, 9).bytes << @count
    sum = 0
    i = 0
    f = 0.5
    while i < 200
      sum += put64(buf, i % 9, i * 0x0101010101010101 % (1 << 62)).getbyte(i % 16)
      f = f * 1.25 + i
      put32(buf, 12, i)
      i += 1
    end
    r << sum << f << buf.bytes
  end
end
class Odd < Writer
  def put32(out, at, v) = out.bytesplice(at, 4, [v + 1].pack("V"))
end
class Base
  def put16(out, at, v) = out.bytesplice(at, 4, [v].pack("V"))
  def go(out) = put16(out, 0, 0x61626364)
end
class Other < Base
  def put16(out, at, v) = out << "#{at}:#{v}"
end
[Writer.new.run, Odd.new.run, Base.new.go("0000".b + ""), Other.new.go("0000".b + "")]
