# A rescue inside an ensure with an else clause and several handlers, in a method and in a block: the else value, a raise
# in the else clause (the ensure clause runs, the error goes on), a return from it, and break and next in a block's.
$log = []
class ElseErr < StandardError; end
def run(x)
  raise ArgumentError, "arg" if x == 1
  raise TypeError, "type" if x == 2
  raise IndexError, "index" if x == 3
  x
rescue ArgumentError
  $log << :arg
  :arg
rescue TypeError, IndexError => e
  $log << e.message
  :other
else
  $log << [:else, x]
  raise ElseErr, "from else" if x == 4
  return :early if x == 5
  x * 100
ensure
  $log << [:ensure, x]
end

def guarded(x)
  run(x)
rescue ElseErr => e
  [:caught, e.message]
end

def blocks(xs)
  xs.map do |x|
    begin
      raise ArgumentError, "b#{x}" if x == 1
      x
    rescue ArgumentError => e
      e.message
    else
      next :nexted if x == 2
      break [:broke, x] if x == 3
      x + 1000
    ensure
      $log << [:bens, x]
    end
  end
end

[run(0), run(1), run(2), run(3), guarded(4), run(5), blocks([0, 1, 2]), blocks([1, 3, 4]), $log]
