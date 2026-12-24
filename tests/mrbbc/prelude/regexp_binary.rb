# regexps made of BINARY Strings with bytes past ASCII
CONTROL   = (0x0..0x1f).map(&:chr).join + "\x7f"
DELIMS    = '<>#%"'
UNWISE    = '{}|\\^[]`'
NONASCII  = (0x80..0xff).map(&:chr).join
p NONASCII.encoding, CONTROL.encoding, NONASCII.bytesize, 0x80.chr.encoding
UNESCAPED = /([#{Regexp.escape("#{CONTROL} #{DELIMS}#{UNWISE}#{NONASCII}")}])/
p UNESCAPED.source.encoding, UNESCAPED.source.bytesize
p "a b<c>".gsub(UNESCAPED) { |c| "%%%02X" % c.ord }
p "a\xE9b".b.gsub(UNESCAPED) { |c| "%%%02X" % c.ord }
p "plain" =~ UNESCAPED, "\xFF".b =~ UNESCAPED
NOT = /[^\xC0-\xFF]/n
p NOT =~ "\xC1a".b
r = Regexp.new("\xE9".b)
p r =~ "x\xE9".b
begin
  p r =~ "é"
rescue => e
  p e.class
end
p Regexp.escape("a.b").encoding, Regexp.escape("é.").encoding, Regexp.escape("\xE9.".b)
two = /x#{UNESCAPED}/
p two =~ "x\xE9".b, Regexp.new(r) =~ "\xE9".b
p Regexp.union("\xE9".b, "a") =~ "x\xE9".b, Regexp.union(r, /b/) =~ "\xE9".b
