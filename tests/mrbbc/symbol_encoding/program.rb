# Symbol <-> String encodings, as CRuby keeps them: an ASCII-only symbol's name is US-ASCII, a non-ASCII one keeps its
# string's encoding, and the BINARY symbol of a UTF-8 name's bytes is a different symbol (another Hash key, another hash).
# An invalid UTF-8 name raises EncodingError, which ends the program (the exit status is compared too).
bytes = "caf\xC3\xA9"
b = bytes.b.to_sym
u = bytes.to_sym
out = []
out << :abc.to_s.encoding.name
out << "abc".b.to_sym.to_s.encoding.name
out << "abc".b.to_sym.equal?(:abc).inspect
out << b.to_s.encoding.name
out << u.to_s.encoding.name
out << (b == u).inspect
out << (u == "café".to_sym).inspect
out << (b.hash == u.hash).inspect
out << b.to_s.bytesize.to_s
out << "#{b}".encoding.name
out << "#{u}".encoding.name
out << [:a, :b].join.encoding.name << [1, b].join.encoding.name << [[], "a"].join.encoding.name << [].join.encoding.name
h = {}
h[b] = 1
h[u] = 2
out << h.size.to_s << h[b].to_s << h[u].to_s
g = { b => 1, u => 2, b => 3 }
out << g.size.to_s << g[b].to_s
out << g.keys.map { |k| k.to_s.encoding.name }.join(',')
begin
  b.to_s + "é"
  out << 'joined'
rescue Encoding::CompatibilityError => e
  out << "compat: #{e.class}"
end
begin
  "\xFF".to_sym
  out << 'interned'
rescue EncodingError => e
  out << "#{e.class}: #{e.message.b.inspect}"
end
puts out
"\xFE".to_sym
