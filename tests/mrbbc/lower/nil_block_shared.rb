# Calls without a block share one nil slot of the frame: a block given to one call is never seen by a later call without
# one, in a loop or after a block parameter was set.
class Acc
  def initialize = @log = []
  def take(x, &b) = @log << (b ? b.call(x) : [:none, x])
  def given?(x) = block_given? ? yield(x) : -x
  def pass(x, &b) = take(x, &b)
  def log = @log
end

def run
  a = Acc.new
  r = []
  3.times do |i|
    a.take(i)
    a.take(i) { |v| v * 10 }
    a.pass(i)
    a.pass(i) { |v| v + 100 }
    r << a.given?(i)
    r << a.given?(i) { |v| v * 2 }
    r << a.given?(i)
  end
  [a.log, r, [1, 2].map { |x| a.given?(x) }]
end
run
