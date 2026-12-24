# Digest::SHA256.hexdigest and .digest need no host (the values are CRuby's and FIPS 180-4's; the lengths are around the
# last block's edge), also with an argument that branches.
require "digest"
v = ["", "abc", "a" * 55, "a" * 56, "a" * 63, "a" * 64, "a" * 119, "a" * 120, "\u00e9\x00z" * 1000]
r = v.map { |s| Digest::SHA256.hexdigest(s)[0, 12] }
raw = Digest::SHA256.digest("abc")
more = v.size > 3
wrong = begin
  Digest::SHA256.hexdigest(3)
rescue TypeError => e
  e.message
end
[r, raw.bytes[0, 4], raw.size, raw.encoding.to_s, Digest::SHA256.hexdigest("x").encoding.to_s,
 Digest::SHA256.hexdigest(more ? "abc" : nil) == Digest::SHA256.hexdigest("a" + (more && "bc")), wrong]
