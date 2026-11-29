def f
  yield 1
  yield 2
  5
end
f { |v| return v * 10 if v == 2 }
7
