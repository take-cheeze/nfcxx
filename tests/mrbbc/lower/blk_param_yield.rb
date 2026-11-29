def f(a, &b)
  yield a + 1
end
f(3) { |x| x * 10 }
