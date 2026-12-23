# An exception keeps a message that is no String as the object: message, to_s and inspect are of its to_s, made at each call
# (a to_s of the program too), == compares the objects, and nil stays "no message".
class Tag
  def initialize(n) = @n = n
  def to_s = "tag#{@n}"
end
class Counter
  def initialize = @n = 0
  def to_s = "call#{@n += 1}"
end
def msg_of
  yield
rescue => e
  [e.class, e.message, e.message.class, e.to_s, e.inspect]
end
a = RuntimeError.new(42)
b = RuntimeError.new(42)
r = []
r << [a.message, a.message.class, a.to_s, a.inspect, a == b, a == RuntimeError.new("42"), a == RuntimeError.new(43)]
r << (RuntimeError.exception(k: 1).message == { k: 1 }.to_s)
r << RuntimeError.new(nil).message
r << RuntimeError.new(:a).message
r << StandardError.new([1, 2]).message
r << StandardError.new([1, 2]).inspect
r << StandardError.new(Tag.new(3)).message
r << StandardError.new(Tag.new(3)).inspect
fm = StandardError.new(1.5)
r << fm.full_message.split(": ", 2)[1]
r << msg_of { raise ArgumentError, :sym }
r << msg_of { raise ArgumentError, 7 }
r << msg_of { raise TypeError.new(Tag.new(1)) }
r << msg_of { raise a }
r << msg_of { raise a, 5 }
r << a.exception(9).message
r << a.exception([]).inspect
r << (a.exception(Tag.new(2)) == a)
r << StandardError.new(false).message
r << StandardError.new("").inspect
r << StandardError.new(:"").inspect
c = StandardError.new(Counter.new)
r << [c.message, c.to_s, c.inspect, c.message]
big = RuntimeError.new(Array.new(40) { |i| "item#{i}" })
r << big.message.size
r << msg_of { raise big }[1].size
r
