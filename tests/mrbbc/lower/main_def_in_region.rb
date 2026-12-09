# a def in a protected region of the main program (its begin/ensure and begin/rescue): the region reads the main
# program's visibility slot through its record, as a class body's region does
x = 1
begin
  def twice(n) n * 2 end
ensure
  x += 1
end
begin
  def thrice(n) n * 3 end
  raise "boom"
rescue => e
  def quad(n) n * 4 end
  x += 10
end
[twice(21), thrice(2), quad(3), x, e.message]
