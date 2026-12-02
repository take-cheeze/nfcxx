def f(x)
  begin
    x + 1
  rescue ArgumentError
    0
  ensure
    $log = 1
  end
end
f(1)
