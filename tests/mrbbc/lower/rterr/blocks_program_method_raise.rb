# An error raised in a literal block that a program method's second entry calls directly (pblk_sites), uncaught.
def my_times(n)
  i = 0
  while i < n
    yield i
    i += 1
  end
end
total = 0
my_times(5) { |i| total += 10 / (2 - i) }
total
