def f(x)
  begin
    x + 1
  ensure
    x = 0
  end
end
f(4)
