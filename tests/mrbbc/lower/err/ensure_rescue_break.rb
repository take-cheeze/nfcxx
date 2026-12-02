def f(x)
  i = 0
  while i < 3
    begin
      i = i + 1
      break if x
    rescue ArgumentError
      i = 0
    ensure
      $log = i
    end
  end
  i
end
f(true)
