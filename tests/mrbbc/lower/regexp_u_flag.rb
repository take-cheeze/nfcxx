# A regexp literal with the /u flag (UTF-8, the default encoding here) matches as without it, with a Unicode class and a code point
# range; the /n literal beside it stays a byte regexp. The .want is CRuby's (the pinned mruby's onigmo rejects \uD7FF in a class).
clean = /[^\x09\x0A\x0D\x20-\uD7FF\uE000-\uFFFD\u{10000}-\u{10FFFF}]/u
texts = ["ok\tfine", "nul\u0000x", "emoji \u{1F600}", "\u65E5\u672C\u8A9E", "bad\uFFFEend"]
result = texts.map { |t| [t.gsub(clean, "?").bytes.size, t.match?(clean)] } +
         [/a+/u.match("caab")[0], /\u00e9/u =~ "caf\u00e9", /\u00e9/u.source.bytes, /a/n.match?("a")]
result
