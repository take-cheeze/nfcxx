# The encoding of a join of Strings only (join_strs), as CRuby gives it: the first piece's, until a piece with a non-ASCII byte
# gives its own; two such encodings do not join. The reference mruby has no encodings (join_strs_enc.want is CRuby's answer).
def enc(a, s = nil)
  a.join(s).encoding.to_s
rescue Encoding::CompatibilityError
  :incompatible
end
def bin(s) = s.dup.force_encoding("BINARY")
a = ["a", "b"]
b = [bin("a"), "b"]
hi = ["é", "a"]
r = [enc(a), enc(b), enc(hi), enc([bin("a"), "é"]), enc([bin("a"), "b"], "é"), enc(["a", bin("\xff")]), enc(["é", bin("\xff")])]
r << enc([bin("\xff"), "a"], "é") << enc(["é", bin("a")]) << enc([bin("")])
t = [bin("a"), "b"].join
t << "é"
r << t.encoding.to_s << t.bytesize
r
