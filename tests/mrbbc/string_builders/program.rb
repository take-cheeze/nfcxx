# String#reverse, center, ljust and rjust (tests/mrbbc/string_builders): the results take the receiver's tag, or the
# pad's when an ASCII-only receiver meets a non-ASCII pad; the width and the padding count characters in a UTF-8 result
# and bytes otherwise. The MatchData substrings (pre_match, post_match, [] and captures) and a Hash key snapshot keep the
# subject's tag. Each line is the bytes of a result (written raw) or the encoding name of one. The last line is 0, the
# exit status.
out = []
out << "héllo".reverse.b << "héllo".reverse.encoding.name
out << "héllo".b.reverse.b << "héllo".b.reverse.encoding.name
out << "ab".encode("US-ASCII").reverse.encoding.name
out << "a\xffb".reverse.b
out << "日本語".reverse.b
out << "".reverse.encoding.name
out << "ab\xe3\x81".reverse.b
out << "héllo".center(9, "*").b
out << "héllo".ljust(8, "ab").b
out << "x".rjust(4, "éa").b
out << "ab".b.center(7, "xy").b << "ab".b.center(7, "xy").encoding.name
out << "ab".encode("US-ASCII").ljust(5).encoding.name
out << "ab".ljust(1).encoding.name
out << "ab".center(-3).b
out << "ab".ljust(2.7).b
out << "héllo".rjust(7).b
out << "ab".center(5, "xyz").b
out << "a\xffb".ljust(6, "*").b
out << "".center(3, "é").b << "".center(3, "é").encoding.name
out << "ab".b.ljust(5, "é").b << "ab".b.ljust(5, "é").encoding.name
out << "é".ljust(4, "x".b).encoding.name
out << "ab".b.center(6, "é".b).b << "ab".b.center(6, "é".b).encoding.name
out << "ab".b.ljust(1, "é").encoding.name
out << "ab".ljust(5, "\xff".b).b << "ab".ljust(5, "\xff".b).encoding.name
out << "é".ljust(4, "\xff").b
out << "ab".encode("US-ASCII").center(6, "é").encoding.name
out << "a\xffb".ljust(6, "é").b
def zero_pad(out)
  "ab".ljust(6, "")
  out << "no error"
rescue ArgumentError
  out << "zero width"
end
def compat_no_padding(out)
  "é".ljust(1, "éa".b)
  out << "no error"
rescue Encoding::CompatibilityError
  out << "compat no padding"
end
def compat_binary(out)
  "é".b.ljust(4, "é")
  out << "no error"
rescue Encoding::CompatibilityError
  out << "compat binary"
end
def pad_nil(out)
  "ab".ljust(5, nil)
  out << "no error"
rescue TypeError
  out << "pad nil"
end
def width_nil(out)
  "ab".ljust(nil)
  out << "no error"
rescue TypeError
  out << "width nil"
end
zero_pad(out)
compat_no_padding(out)
compat_binary(out)
pad_nil(out)
width_nil(out)
m = "héllo".b.match(/l+/)
out << m.pre_match.encoding.name << m.post_match.encoding.name << m[0].encoding.name
mc = "héllo".b.match(/(l)(o)/)
out << mc[1].encoding.name << mc.captures[1].encoding.name
mu = "héllo".match(/(l)(o)/)
out << mu.pre_match.encoding.name << mu.captures[0].encoding.name
out << "hello".encode("US-ASCII").match(/l+/).pre_match.encoding.name
h = {}
k = "ab".b
h[k] = 1
h.each { |kk, vv| out << kk.encoding.name }
hu = {}
hu["cd"] = 2
hu.each { |kk, vv| out << kk.encoding.name }
$stdout.write(out.join("\n") + "\n")
0
