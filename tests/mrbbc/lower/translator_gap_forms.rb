# Forms the translator of scripts/monomir-to-pathb.rb uses that the runtime refused: a named group of a MatchData by
# Symbol and by String (a name of the pattern that did not match is nil), a splat of more than 16 arguments into
# Hash#except and values_at, and a Symbol block of a builtin outside the short table (strip, lines, chomp).
out = []
m = /(?<key>\w+)=(?<value>\d+)(?<rest>;)?/.match("width=42")
out << m[:key] << m["value"] << m[:rest] << m[0] << m[2]
"a=1,b=2".scan(/(?<k>\w)=(?<v>\d)/) { out << $~[:k] + $~[:v] }
out << "x=7".sub(/(?<n>\w)=(?<d>\d)/) { $~[:d] + $~[:n] }
begin
  m[:nope]
rescue IndexError => e
  out << e.message
end
out << m.begin(:value) << m.end("key") << m.offset(:value)
h = {}
40.times { |i| h["k#{i}"] = i }
drop = (0...30).map { |i| "k#{i}" }
out << h.except(*drop).keys.size << h.values_at(*drop).sum
out << [" a ", "b\n"].map(&:strip) << ["a\nb", "c"].map(&:lines) << ["x\n", "y"].map(&:chomp)
out
