# RECV_GUARD at a site whose argument types the facts know (specialized entries)
class Tally
  def add(i) = i + 1
  def scale(x) = x * 2
end
class Other
  def add(i) = i - 1
end
def run(list)
  t = 0
  list.each do |o|
    100.times { |i| t += o.add(i) }
  end
  t
end
a = run([Tally.new, Other.new])
b = [Tally.new, nil].map { |o| o ? o.scale(1.5) : 0 }
puts a, b.join(" ")
