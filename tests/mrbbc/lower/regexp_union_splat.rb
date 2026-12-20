# Regexp.union(*patterns) with a splat (ActiveSupport's JSON encoding builds its escape regexps this way)
chars = ["<", ">", "&"]
r = Regexp.union(*chars)
[r.source, "a<b>&c".gsub(r) { |m| "[" + m + "]" }, Regexp.union(*(chars - ["&"])).source, Regexp.union(*[]).source, Regexp.union("a", "b").source]
