# The case mappings with CRuby's options (the pinned mruby takes none, so the value is CRuby's): :ascii maps ASCII
# letters only, :turkic maps I to U+0131 and i to U+0130 (and back), :lithuanian and :fold change no ASCII letter, a
# non-UTF-8 receiver maps ASCII letters only whatever the option, and the bang forms give nil when nothing changes.
# Non-ASCII results are compared by their bytes.
t = "Istanbul iI"
s = "fIx"
s.upcase!(:turkic)
u = "abc"
result = [t.downcase(:turkic).bytes, t.upcase(:turkic).bytes, t.capitalize(:turkic).bytes, t.swapcase(:turkic).bytes,
          t.downcase(:ascii), t.downcase(:fold), t.upcase(:lithuanian), t.downcase(:turkic, :lithuanian).bytes,
          t.downcase(:lithuanian, :turkic).bytes, "\u0131\u0130".upcase(:turkic).bytes, "\u0130".downcase(:turkic),
          "\u0130".downcase(:lithuanian).bytes, "\u0131x".capitalize(:turkic),
          "\u0130\u0131".swapcase(:lithuanian).bytes, "I".b.downcase(:turkic).encoding, "I\xff".downcase(:ascii).bytes,
          "\u65e5 I\u3000".downcase(:turkic).bytes, s.bytes, u.downcase!(:turkic), u, "".capitalize(:ascii),
          "aB".swapcase!(:ascii)]
result
