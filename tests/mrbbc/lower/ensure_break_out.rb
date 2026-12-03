# A break out of a rescue inside an ensure (a method): the ensure clause runs before the loop is left, from the body or from the
# rescue clause, and its effect is seen after the loop.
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

def g(x)
  n = 0
  while n < 5
    begin
      n += 1
      raise ArgumentError if n == x
    rescue ArgumentError
      $seen = n
      break
    ensure
      $fin = n
    end
  end
  n
end

[f(true), $log, f(false), $log, g(2), $seen, $fin, g(9), $fin]
