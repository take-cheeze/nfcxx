def pick(a, b, c)
  x = nil
  begin
    break if a; x = :a
    break if b; x = :b
    break if c; x = :c
  end until true
  x
end
r = [pick(true, false, false), pick(false, true, false), pick(false, false, true), pick(false, false, false)]
i = 0
begin
  i += 1
  break if i > 5
end until true
r << i
r
