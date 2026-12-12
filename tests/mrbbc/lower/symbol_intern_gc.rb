s = "kept"
a = s.to_sym
s << " changed"
i = 0
while i < 1800
  text = "item#{i}"
  text.to_sym
  i += 1
end
[a, a.to_s, a == "kept".intern, a.intern, :one.to_sym, "".intern]
