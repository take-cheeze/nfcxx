out = []
[
  "",
  "a",
  "ab",
  "abc",
  "abcd",
  "\x00\x01\x02\xfe\xff".b,
  "a" * 45,
  "a" * 46,
  "subjects?_d=1&x=2"
].each do |s|
  e = Base64.encode64(s)
  se = Base64.strict_encode64(s)
  ue = Base64.urlsafe_encode64(s)
  ue_np = Base64.urlsafe_encode64(s, padding: false)
  out << [e, se, ue, ue_np]
  out << [Base64.decode64(e) == s.b, Base64.strict_decode64(se) == s.b,
          Base64.urlsafe_decode64(ue) == s.b, Base64.urlsafe_decode64(ue_np) == s.b]
end
out << Base64.decode64("  Y\nW\tI=\n")
out << Base64.strict_encode64("x").encoding.name
out << Base64.decode64("YQ==").encoding.name
out
