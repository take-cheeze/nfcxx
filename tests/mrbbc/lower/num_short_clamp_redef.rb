# NUM_SHORT against a program's own clamp: a method of the name anywhere in the program keeps every site the send.
class Meter
  def clamp(a, b) = [:meter, a, b]
end
def cl(x, l, h) = x.clamp(l, h)
out = []
out << [cl(5, 1, 10), cl(50, 1, 10), cl(Meter.new, 1, 10), cl(2.5, 0, 1)]
out
