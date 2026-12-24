module M
  def -(o) = :minus
  def moo = 1
  def +(o) = :plus
end
Regexp.include(M)
Symbol.include(M)
p(/a/.moo)
p(/a/.send(:-, 1))
p(:a + 2)
p(/a/ - /b/)
begin
  :a - 1
  :b * 2
rescue NoMethodError
  puts "no *"
end
class Range
  def *(n) = [min * n, max * n]
end
p (1..3) * 2, nil == false
