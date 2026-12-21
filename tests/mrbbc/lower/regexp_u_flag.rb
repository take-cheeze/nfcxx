# A regexp literal with the /u flag (UTF-8, the default encoding here) matches as without it, with a Unicode class and a code point
# range; the /n literal beside it stays a byte regexp.
clean = /[^\x09\x0A\x0D\x20-\uD7FF\uE000-\uFFFD\u{10000}-\u{10FFFF}]/u
["ok\tfine", "nul\u0000x", "emoji \u{1F600}", "日本語", "bad\uFFFEend"].map { |t| [t.gsub(clean, "?"), t.match?(clean)] } +
  [/a+/u.match("caab")[0], /é/u =~ "caf\u00e9", /é/u.source, /a/n.match?("a")]
