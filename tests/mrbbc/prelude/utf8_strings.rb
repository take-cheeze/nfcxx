# A UTF-8 String counts characters: lengths, indices, slices, matches, inspect, case mappings.
def show(label)
  puts "#{label}: #{yield.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class} #{e.message}"
end

TEXTS = ["héllo 日本", "naïve café", "日本語", "😀 a\u0301 ok", "plain", "", "ÀÉß ŉ ǆ İı", "ΑΣ ὈΔΥΣΣΕΎΣ", "tab\té\n\u0001\u007f\u0085\u200b\u{10ffff}"].freeze

TEXTS.each do |s|
  show("inspect") { s }
  show("size") { [s.size, s.length, s.bytesize, s.to_sym.size, s.to_sym] }
  show("each index") { (-s.size - 1..s.size).map { |i| s[i] } }
  show("pairs") { [s[0, 2], s[1, 3], s[-2, 2], s[2, 0], s[s.size, 1], s[s.size + 1, 1], s[1, -1]] }
  show("ranges") { [s[1..], s[..-2], s[1..2], s[1...-1], s[-3..], s[5..], s[20..], s[..0], s[3..1]] }
  show("range vars") { a = 1; b = -2; [s[a..b], s[a...b], s[b..], s[0..a]] }
  show("slice") { [s.slice(1), s.slice(0, 3), s.slice(1..)] }
  show("each_char") { out = []; r = s.each_char { |c| out << c }; [out, r.equal?(s), s.chars, s.each_char.to_a] }
  show("each_char index") { s.each_char.with_index.map { |c, i| [i, c] }.last(2) }
  show("case") { [s.upcase, s.downcase, s.capitalize, s.swapcase] }
  show("case syms") { [s.to_sym.upcase, s.to_sym.capitalize] }
  show("fold") { [s.downcase(:fold), s.upcase(:ascii), s.upcase(:turkic), s.downcase(:turkic)] }
  show("case bang") { %i[upcase! downcase! capitalize! swapcase!].map { |m| t = s.dup; r = case m when :upcase! then t.upcase! when :downcase! then t.downcase! when :capitalize! then t.capitalize! else t.swapcase! end; [r, t] } }
  show("chop") { [s.chop, s.dup.chop!, s.chomp("é"), s.chr, s.reverse] }
  show("succ") { [s.succ] }
  show("just") { [s.center(12, "é*"), s.ljust(12, "."), s.rjust(12)] }
  show("codepoints") { [s.codepoints, s.empty? ? nil : s.ord] }
  show("freeze") { [s.frozen?, s.dup.frozen?, s.encoding, s.valid_encoding?] }
end

s = "héllo wörld, héllo"
show("index") { [s.index("l"), s.index("wö"), s.index("héllo", 1), s.index("l", 4), s.index("l", -3), s.index("zz"), s.index("", 18), s.index("", 19), s.index("o", 99)] }
show("index re") { [s.index(/w/), s.index(/l+/, 5), s.index(/h/, -5), s.index(/$/), s.index(/x/)] }
show("rindex") { [s.rindex("l"), s.rindex("héllo"), s.rindex("héllo", 12), s.rindex("l", 9), s.rindex("lo", 3), s.rindex("ö", -5), s.rindex(""), s.rindex("", 3), s.rindex("l", -99)] }
show("rindex ascii") { t = "hello hello"; [t.rindex("lo", 3), t.rindex("lo", 9), t.rindex("lo", 8), t.rindex("hello", 5)] }
show("rindex re") { [s.rindex(/l/), s.rindex(/h/, 5), s.rindex(/ö/)] }
show("byteindex") { [s.byteindex("l"), s.byteindex("w", 3), s.byteslice(0, 3), s.getbyte(1)] }
show("=~") { [s =~ /wö/, $~.begin(0), $~.end(0), $~.offset(0), $~.pre_match, $~.post_match, /ld/ =~ s, s.to_sym =~ /w/] }
show("match") { m = s.match(/(?<a>é)(l+)?/); [m, m[:a], m.begin(:a), m.to_a, m.pre_match] }
show("match pos") { [s.match(/l/, 5)&.begin(0), s.match?(/h/, 14), s.match(/é/, 2)&.begin(0)] }
show("scan") { [s.scan(/[éö]/), s.scan(/./).size, s.scan("él"), s.scan(/(.)(ö)/)] }
show("sub") { [s.sub("é", "e"), s.gsub(/[éö]/) { |c| c.upcase }, s.gsub("é", "é" => "E"), s.tr("éö", "eo"), s.delete("é"), s.count("éö"), s.squeeze("l"), s.delete("^éö")] }
show("split") { ["日,本".split(","), "日本".split(""), "a é b".split, "日 本 語".split(/ /, 2), "éaéb".split("é")] }
show("partition") { [s.partition("ö"), s.rpartition("é"), s.partition(/w./)] }
show("insert") { [s.dup.insert(2, "日"), s.dup.insert(-1, "日"), s.dup.insert(-3, "日")] }
show("aset") do
  a = s.dup; a[1] = "e"
  b = s.dup; b[1..2] = "日"
  c = s.dup; c[7, 2] = ""
  d = s.dup; d["ö"] = "o"
  e = s.dup; e[/rl/] = "日本"
  f = s.dup; f[-1] = "é"
  g = s.dup; g["llo wö"] = "é"
  [a, b, c, d, e, f, g]
end
show("aset out") { a = s.dup; a[30] = "e" }
show("slice!") { a = s.dup; [a.slice!(1), a.slice!(0..1), a.slice!(-2, 2), a.slice!("ö"), a.slice!(/w./), a] }
show("start") { [s.start_with?("hé"), s.end_with?("llo"), s.include?("ö"), s.delete_prefix("hé"), s.delete_suffix("llo")] }
show("compare") { ["é" <=> "z", "é" == "e\u0301", "ÉA".casecmp?("éa"), "ÉA".casecmp("éa"), "straße".casecmp?("STRASSE"), "é".eql?("é"), "é".hash == "é".dup.hash] }
show("symbols") { [:"é", :"日本", :"é a", { "é": 1, "日 本" => 2 }, :"é"[0], :"日本".length] }
show("format") { ["%5s|" % "é", "%-5s|" % "日本", "%.2s|" % "日本語", format("%c", "日本"), format("%c", 0x65e5), "%p" % ["é"]] }
show("invalid") { t = "a\xffé"; [t, t.size, t[1], t.chars, t.valid_encoding?, t.scrub, t.reverse, t.chop, t.index("é"), t.inspect.encoding] }
show("invalid case") { "a\xffé".upcase }
show("invalid ord") { "\xff".ord }
show("binary") { t = "é日".b; [t, t.size, t[0], t.chars, t.upcase, t.index("\xE6".b), t.encoding] }
show("ascii") { t = "ab".encode("US-ASCII"); [t.size, t[0], t.inspect, t.encoding] }
show("retag") { t = "é日".b; t.force_encoding("UTF-8"); [t.size, t, t.b.size] }
show("append") { t = +"a"; t << "é"; t << "日" << 0x65e5; [t.size, t[1], t, t.unpack("U*"), [233, 26085].pack("U*").size] }
show("escapes") { ["é\#{x} \#$a #a \"q\" \\ \e\a\b\v\f\r", "\0é", "\u00a0\u00ad\u3000", "\x7f", "\x01"] }
show("array") { [["é", ["日"]], ["é", ["日"]].to_s, "#{["é"]}", ["é"].join("日").size] }
show("long") { t = "é" * 300; [t.size, t[200, 150].size, t[299], t[300], t[10..].size, t.index("x"), t[0, 200].size] }
show("upto") { ["é".upto("ì").to_a, ("あ".."お").to_a, ("a".."e").include?("c")] }
show("lines") { ["é\n日\n".lines, "é\n日\n".each_line.map(&:size), "é\r\n".chomp] }
show("center") { ["é".center(5, "日本"), "日".ljust(1)] }
show("sum") { ["é日".sum, "é日".bytes, "é日".hex, "１".to_i, " é ".strip, "日本".hash == "日本".dup.hash] }
show("grapheme") { ["e\u0301a".grapheme_clusters.size, "👨‍👩‍👧".size, "👨‍👩‍👧".grapheme_clusters.size] }
show("max") { [%w[é z a].max, %w[é z a].sort, %w[日本 é abc].max_by(&:size), %w[日本 é abc].map(&:length)] }
show("normalize") do
  s = "e\u0301 ﬁ Å ガ"
  %i[nfc nfd nfkc nfkd].map { |form| [s.unicode_normalize(form).codepoints, s.unicode_normalized?(form)] }
end
show("normalize!") { a = +"e\u0301"; [a.unicode_normalize!, a.size, "abc".unicode_normalize, "é".unicode_normalized?] }
show("normalize form") { "é".unicode_normalize(:x) }
show("normalize binary") { "é".b.unicode_normalize }
show("ord at") { s = "aéb"; [s[1].ord, s[0].ord, s[1] == "é", s[2] == "b", %w[é b].include?(s[1]), s[-1].ord] }
SUCC = ["\u{10FFFF}", "\u07ff", "\uffff", "\u{10FFFF}\u{10FFFF}", "é\u07ff", "aé!", "zé", "9é", "é9", "éz", "Zé9", "ÿz9", "١٩",
        "٩", "ー", "!é!", "-é9z", "<é>", "\xff", "é\xff", "\ud7ff", "。", "z。", "。。", "éÿ!", "éa!z", "日z", "z日", "Ωω", "é😀"]
show("succ all") { SUCC.map(&:succ) }
show("tr") { ["héllo".tr("é", "e"), "héllo".tr("a-z", "é"), "日本".tr("日本", "ab"), "aéb".tr("^é", "*"), "aébc".tr("a-c", "é日")] }
show("tr long") { ["日本語 kana かな".tr("一-龥", "*"), "かな".tr("ぁ-ん", "ァ-ン"), "aé".tr("a-é", "A-É"), "éa".tr("é", ""), "aé".tr("^a", "")] }
show("tr_s") { ["aéb".tr_s("aé", "x"), "ééa".tr_s("é", "日"), "日日本".tr_s("日", "")] }
show("tr range") { "é".tr("é-a", "b") }
show("tr broken") { "é\xff".tr("a", "b") }
show("squeeze") { ["日日本".squeeze, "日日本本".squeeze("日"), "aabbéé".squeeze("a-bé", "^b"), (+"日日").squeeze!, "日本".squeeze("é")] }
show("delete") { ["日本".delete("日"), "héllo".delete("a-zé", "^l"), "é\\-a".delete("\\-"), "héllo".delete("^é")] }
show("count") { ["é-a".count("é\\-a"), "éé".count("é", "é"), "日本a".count("^a"), "日本a".count("一-龥"), "abc".count("a\\-c")] }
show("count range") { "é".count("é-a") }
show("count broken") { "é".delete("\xff") }
show("special casing") { ["ΑΣ".downcase, "ΣΑΣ ΣΣ".swapcase, "ΣΑΣ".capitalize, "ας".upcase, "ς Σ".downcase, "ß".upcase, "ǆ".capitalize] }
show("append code") { a = +"é"; a << 233 << 26085 << 0x1F600; [a, a.size] }
show("append surrogate") { +"" << 0xD800 }
