# String: hex, oct, []= of an index, a Range and a String, prepend of several, and Symbol#to_proc.
r = []
r << begin
  [:upcase.to_proc.call("x"), %w[a b].map(&:upcase.to_proc), %i[a b].map(&:to_proc).map { |f| f.lambda? }, :+.to_proc.call(1, 2)]
end
r << begin
  ["0x1f".hex, "1F".hex, "-0x1f".hex, "zz".hex, "17".oct, "0x1f".oct, "0b101".oct, "0o17".oct, "0d19".oct, "-017".oct, "789".oct, " 12".oct, "".oct, "1_7".oct]
end
r << begin
  s = +"hello"; s[0] = "J"; s[-1] = "y"; s[1..2] = "EL"; s["l"] = "-"; s[5] = "!"; s[1, 2] = ""; s
end
r << begin
  s = +"hello"; begin; s[9] = "x"; rescue IndexError => e; e.message; end
end
r << begin
  s = +"hello"; begin; s["zz"] = "x"; rescue IndexError => e; e.message; end
end
r << begin
  s = +"hello"; begin; s[7..8] = "x"; rescue RangeError => e; e.message; end
end
r << begin
  s = +"abc"; s.prepend("x", "y"); s.prepend; s.prepend(s, s); s
end
r
