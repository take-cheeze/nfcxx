# the implicit conversions and freezing
def t(*) = begin; p yield; rescue => e; p e.class, e.message; end
x = ["a", [1], {a: 1}, 3, 2.5, :s, nil, "1".."2", /r/]
t { x[0].to_str }
t { x[1].to_ary }
t { x[2].to_hash }
t { x[3].to_int }


t { nil.to_a }
t { x[2].to_proc.call(:a) }
t { x[3].integer? }
t { x[3].to_c }
t { x[3].rationalize }
t { x[8].to_s }
t { (+"").to_str.frozen? }
# frozen_string_literal: true
def ck(n) = begin; p [n, yield.frozen?]; rescue => e; p [n, e.class]; end
s = "ab"
ck(:strip) { s.strip }
ck(:chomp) { s.chomp }
ck(:dup) { s.dup }
ck(:range) { s[0..] }
ck(:squeeze) { s.squeeze }
ck(:chop) { s.chop }
ck(:lstrip) { s.lstrip }
ck(:rstrip) { s.rstrip }
ck(:delete) { s.delete("z") }
ck(:tr) { s.tr("z", "y") }
ck(:sub) { s.sub("z", "") }
ck(:gsub) { s.gsub("z", "") }
ck(:encode) { s.encode("UTF-8") }
ck(:b) { s.b }
ck(:center) { s.center(1) }
ck(:ljust) { s.ljust(1) }
ck(:rjust) { s.rjust(1) }
ck(:scrub) { s.scrub }
ck(:downcase) { s.downcase }
ck(:upcase) { "AB".upcase }
ck(:capitalize) { "Ab".capitalize }
ck(:swapcase) { "12".swapcase }
ck(:chompz) { s.chomp("z") }
ck(:delete_prefix) { s.delete_prefix("z") }
ck(:delete_suffix) { s.delete_suffix("z") }
ck(:times) { s * 1 }
ck(:plus) { s + "" }
ck(:reverse) { s.reverse }
ck(:slice) { s.slice(0, 2) }
ck(:part) { s.partition("z")[0] }
ck(:split) { s.split("z")[0] }
ck(:join) { [s].join }
ck(:interp) { "#{s}" }
ck(:format) { format("%s", s) }
ck(:unicode) { s.unicode_normalize }
v = +"2.1"
w = -v
p [w.frozen?, v.frozen?]
ck(:subb) { s.sub("z") { 1 } }
ck(:subh) { s.sub(/z/, {"a" => "b"}) }
