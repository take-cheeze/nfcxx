def g(x)
  begin
    return x * 2 if x > 1
    0
  ensure
    x = 100
  end
end
g(3) + g(0)
