# A MatchData, its groups and the results of scan share a long subject's bytes: no write to any of them reaches another,
# and what is known of the bytes (all ASCII or not) stays right for each. (Sizes in bytes: mruby's `size` counts them.)
OUT = []
LONG = "abcdefghij" * 30

def fresh(tail = "")
  LONG + "<key: " + LONG + ">" + tail
end

# the subject changes after the match
[
  ->(s) { s << "more" }, ->(s) { s[0] = "Z" }, ->(s) { s.upcase! }, ->(s) { s.replace("short") }, ->(s) { s.gsub!("a", "é") },
  ->(s) { s.insert(3, "é") }, ->(s) { s.setbyte(0, 90) }, ->(s) { s.slice!(0, 200) }
].each do |change|
  s = fresh
  m = s.match(/<(\w+): (\w+)>/)
  change.call(s)
  OUT << (m[0].size == 307 && m[1] == "key" && m[2] == LONG && m.pre_match == LONG && s != fresh)
end

# a group changes: not the subject, the match or the group taken again
s = fresh
m = s.match(/<(\w+): (\w+)>/)
g = m[2]
g << "!"
g[1] = "é"
OUT << [s == fresh, m[2] == LONG, g.bytesize, g.ascii_only?, m[2].ascii_only?, s.ascii_only?]

# the subject becomes one that is not all ASCII, and a part of such a one that is
s = fresh
s =~ /key/
s.ascii_only?
s << "é"
OUT << [s.bytesize, s.ascii_only?, s.byteindex("é"), s.byteindex("a", 607), $~.pre_match.ascii_only?]
s = "é" * 200 + LONG + "é"
s =~ /[a-z]+/
OUT << [$~[0].size, $~[0].ascii_only?, $~[0].index("j", 290), s.byteindex("a"), s.byteindex("é", 402), s[200, 5], s[499, 2] == "jé", $~.pre_match.bytesize]
s = fresh("é")
s =~ /<.*>/
OUT << [$~[0].ascii_only?, s.ascii_only?, s.byteindex("<"), s.byteindex("é"), s[607, 2] == ">é", s.bytesize]

# scan, with and without groups or a block, and gsub's block: each piece is one of its own
s = fresh("\n" + LONG)
parts = s.scan(/[a-j]+/)
parts[0] << "x"
pairs = s.scan(/(\w+): (\w+)/)
pairs[0][1].upcase!
OUT << [parts.map(&:size), pairs[0][0], pairs[0][1][0, 3], s == fresh("\n" + LONG)]
seen = []
s.scan(/[a-j]{100,}/) { |part| seen << part.dup; part << "x" }
OUT << [seen.map(&:size), s.size]
s = fresh
t = s.gsub(/[a-j]{100,}/) { |part| part << "+"; part.size.to_s }
OUT << [t, s.size]
none = s.gsub(/#/) { "" }
none << "#"
OUT << [none.size, s.size]

# a frozen subject, and one that nothing else refers to when a collection comes
s = fresh.freeze
m = s.match(/<(\w+): (\w+)>/)
OUT << [s.frozen?, m[2].frozen?, m[2].size, (m[2] << "ok").size, s == fresh]
kept = (0...20).map { |i| fresh(i.to_s).match(/<\w+: (\w+)>(\d+)/) }
GC.start
filler = (0...200).map { |i| (i.to_s * 200) }
OUT << [kept.map { |k| k[2] }.join(","), kept.all? { |k| k[1] == LONG }, filler.size]
OUT
