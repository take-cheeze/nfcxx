# Kernel#puts (buffered) and $stdout.write (direct) keep the order of the calls, and a method with two rescue clauses and
# explicit returns in its body gives the same values.
def run_it(x)
  mode = x
  if mode == 0
    puts "zero"
  else
    return 7 if mode == 1
    raise ArgumentError if mode == 2
    raise TypeError if mode == 3
    puts "other"
  end
  0
rescue ArgumentError => e
  2
rescue TypeError => e
  1
end
out = [run_it(0), run_it(1), run_it(2), run_it(3)]
out
