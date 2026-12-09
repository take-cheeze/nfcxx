# A return out of a block taken as a Proc that passes through plain calls (no block): each call's unwind check, the
# function's one unwind exit, a self call and a call on a receiver (under --shared-dispatch, mrbbc_find_and_call_nb with
# NB_UNWIND), a call in a rescue region, and the bind of optional, rest and post parameters with the method's entry.
class Runner
  def run(pr, x)
    pr.call(x)
    :ran
  end

  def twice(pr, x)
    run(pr, x)
    run(pr, x + 1)
  end

  def opt(a, b = 2, *rest, c)
    [a, b, rest, c]
  end
end

def capture(&b)
  b
end

def via_self(r, limit)
  check = capture { |x| return [:self, x] if x > limit }
  helper(r, check, 1)
  helper(r, check, 5)
  [:none, limit]
end

def helper(r, pr, x)
  r.twice(pr, x)
end

def via_send(r, limit)
  check = capture { |x| return [:send, x] if x > limit }
  r.twice(check, 1)
  r.run(check, 7)
  [:none, limit]
end

def in_rescue(r)
  check = capture { |x| return [:rescue, x] if x == 3 }
  begin
    r.twice(check, 2)
    :fell
  rescue ArgumentError
    :rescued
  end
end

class Other
  def ping
    :pong
  end
end

def missing(r)
  r.ping
rescue NoMethodError => e
  e.class
end

r = Runner.new
res = [via_self(r, 4), via_self(r, 9), via_send(r, 1), via_send(r, 6), via_send(r, 9), in_rescue(r), missing(r), missing(Other.new)]
res << r.opt(1, 3) << r.opt(1, 2, 3, 4, 5) << { a: 1, "b" => [1, 2, 3], 3 => { x: [] } } << [[], [1, [2]]]
x = 7
res << (x + 1) << [x, 3][1] << (x * x - 2)
res
