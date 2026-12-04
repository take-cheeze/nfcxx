# sub, gsub, sub!, gsub! and scan with a block, and the last-match globals ($~, $1..$9, $&, $`, $', $+) that =~, match and
# the block forms set (the forms optcarrot's code generator uses).
out = []
code = "a\nbb\nccc"
out << code.gsub(/^(.+)$/) { "  " + $1 }
out << "x1y22z".gsub(/\d+/) { |m| (m.to_i * 2).to_s }
out << "hello world".sub(/o/) { $&.upcase }
out << "abc".gsub(/b/) { nil }
out << "abc".gsub("b") { 7 }
out << "CLK_12 and CLK_3".gsub(/CLK_(\d+)/) { "<" + $1 + ">" }
body = "  when 1 then foo\n  when 2 then bar\n"
out << body.gsub(/^( *)when +(.*?) +then +(.*)/) { $1 + "when #{ $2 }\n" + $1 + "  " + $3 }
s = "if x\n  y\nend\n"
r = s.gsub!(/^( *)(\w+)/) { $1 + $2.upcase }
out << [r, s, s.gsub!(/zzz/) { "q" }, s]
t = "aaa"
out << [t.sub!(/a/) { "b" }, t, t.sub!(/q/) { "b" }]
u = "a-b"
out << [u.gsub!("-", "_"), u, u.sub!(/x/, "y"), u.sub!(/_/, "+"), u]
found = []
"x=1, y=22".scan(/(\w)=(\d+)/) { |name, val| found << [name, val.to_i, $1, $~[2]] }
out << found
words = []
ret = "ab cd".scan(/\w+/) { |w| words << w + $& }
out << [ret, words]
nested = []
"m1 m2".scan(/m(\d)/) { |d| nested << [d, $1] }
out << nested
if "return unless cond\nrest" =~ /\Areturn unless (.*)/
  out << [$1, $', $`, $&, $~[0], $~.pre_match]
end
out << ("key: value" =~ /(\w+): (\w+)/)
out << [$1, $2, $3, $+]
out << ("abc" =~ /z/)
out << [$~, $1]
m = "foo bar".match(/(o+) (b)/)
out << [m[1], $1, $2, $`, $']
out << ("ab" =~ /(a)(x)?/)
out << [$1, $2, $+]
v = "abc".gsub(/[ac]/) { |c| c == "a" ? 1 : :z }
out << v
cnt = 0
"aXbXc".gsub(/X/) { cnt += 1; "-" }
out << cnt
res = "1 2 3".gsub(/\d/) do |d|
  next "n" if d == "2"
  d * 2
end
out << res
first = nil
"p1 p2 p3".scan(/p(\d)/) do |d|
  first = d
  break
end
out << first
out
