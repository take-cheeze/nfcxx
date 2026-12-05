# A bare raise in a rescue clause of a rescue inside an ensure (a method and a block): the rescued error goes on after
# the ensure clause runs, with its class and message.
$log = []
class Boom < StandardError; end
def m(x)
  begin
    raise Boom, "m#{x}" if x > 0
    :fine
  rescue Boom
    $log << :clause
    raise if x == 1
    :kept
  ensure
    $log << [:ens, x]
  end
end
def outer(x)
  m(x)
rescue Boom => e
  [e.class, e.message]
end
def blk(x)
  [x].map do |y|
    begin
      raise ArgumentError, "b#{y}"
    rescue ArgumentError
      raise
    ensure
      $log << [:bens, y]
    end
  end
rescue ArgumentError => e
  e.message
end
[outer(0), outer(1), outer(2), blk(7), $log]
