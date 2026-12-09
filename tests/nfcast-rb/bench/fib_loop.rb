# fib(27) and a 300,000-iteration while loop: calls, integer arithmetic and comparisons
def fib(n) = n < 2 ? n : fib(n - 1) + fib(n - 2)
s = 0
i = 0
while i < 300_000
  s += i * 2 % 7
  i += 1
end
puts fib(27) + s
