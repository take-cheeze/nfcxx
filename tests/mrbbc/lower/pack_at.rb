# the @ directive of pack (pad with NULs to an absolute offset, or cut there) and unpack (move to the offset): ActiveSupport's
# cache coder builds its packed templates from it ("@#{n}C")
t = "@2C"
packed = [7].pack(t)
cut = [1, 2, 3].pack("CCC@1")
[packed.bytes, packed.bytesize, cut.bytes, "abcdef".unpack("@2a2"), [0].pack("@#{[0].pack('@3E').bytesize}l<").bytesize]
