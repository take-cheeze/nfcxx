# String#b is a builtin here (CRuby's answer); the pinned mruby has none
s = 'bytes'
[s.respond_to?(:b), 1.respond_to?(:b), s.respond_to?(:b) ? s.b : nil]
