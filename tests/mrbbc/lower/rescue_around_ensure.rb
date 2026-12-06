# A rescue around an ensure in one method (the ensure's regions in the rescue's region, see "Ensure with rescues"): a raise in
# the ensure's body runs the ensure clause once and then reaches the outer rescue; a raise in the ensure clause itself; a return,
# break and next through the clause with the rescue around; retry of the outer rescue; an else clause; a rescue inside the
# ensure with the rescue around both; an unmatched outer rescue; two rescues around the ensure; the construct in a method
# called from another method's ensure-protected body (an ensure inside a rescue inside an ensure; in one method that is two
# ensures in one catch table, err/ensure_rescue_ensure.rb).
$log = []

def body_raise(x)
  $log << [:start, x]
  begin
    $log << :body
    raise ArgumentError, "a#{x}" if x == 1
    raise TypeError, "t#{x}" if x == 2
    $log << :body_done
  ensure
    $log << [:ens, x]
  end
  :fall
rescue ArgumentError => e
  $log << [:rescued, e.message, $!.message]
  :resc
end

def guard(x)
  body_raise(x)
rescue TypeError => e
  [:outside, e.message]
end

def ens_raise(x)
  begin
    raise ArgumentError, "body" if x == 1
    $log << :eb
  ensure
    $log << :er
    raise IndexError, "from ensure" if x >= 0
  end
  :unreached
rescue ArgumentError, IndexError => e
  [e.class, e.message]
end

def ret_through(x)
  begin
    return [:early, x] if x == 1
    raise ArgumentError, "r" if x == 2
  ensure
    $log << [:ret_ens, x]
  end
  [:late, x]
rescue ArgumentError
  [:rescued_ret, x]
end

def ret_in_rescue_loop(n)
  i = 0
  while i < n
    begin
      i += 1
      next if i == 1
      break if i == 4 && n == 5
      return [:ret, i] if i == 6
      raise IndexError, "i#{i}" if i == 3 && n == 3
    ensure
      $log << [:loop_ens, i]
    end
  end
  [:done, i]
rescue IndexError => e
  [:loop_rescued, e.message, i]
end

$tries = 0
def retrying
  $tries += 1
  begin
    $log << [:try, $tries]
    raise ArgumentError, "again" if $tries < 3
  ensure
    $log << [:try_ens, $tries]
  end
  [:tried, $tries]
rescue ArgumentError
  retry
end

def with_else(x)
  begin
    raise ArgumentError, "e" if x == 1
  ensure
    $log << [:else_ens, x]
  end
rescue ArgumentError
  [:else_rescued, x]
else
  $log << [:else_ran, x]
  [:else_value, x]
end

def resc_in_ens(x)
  begin
    raise ArgumentError, "in" if x == 1
    raise TypeError, "through" if x == 2
    :inner_ok
  rescue ArgumentError => e
    $log << [:inner, e.message]
    raise IndexError, "from clause" if x == 1
  ensure
    $log << [:re_ens, x]
  end
rescue TypeError, IndexError => e
  [:outer, e.class, e.message]
end

def unmatched(x)
  begin
    raise TypeError, "u" if x == 1
  ensure
    $log << [:unmatched_ens, x]
  end
  :u_ok
rescue ArgumentError
  :never
end

def two_around(x)
  begin
    begin
      raise ArgumentError, "inner" if x == 1
      raise TypeError, "outer" if x == 2
    ensure
      $log << [:two_ens, x]
    end
    :two_ok
  rescue ArgumentError => e
    [:first, e.message]
  end
rescue TypeError => e
  [:second, e.message]
end

def caught(x)
  unmatched(x)
rescue TypeError => e
  [:caught, e.message]
end

# the rescue inside the loop: a break and a next held by the ensure leave the rescue's region too
def loop_inside(n)
  i = 0
  out = []
  while i < n
    i += 1
    begin
      begin
        next if i == 1
        break if i == 5
        raise ArgumentError, "a#{i}" if i == 3
        raise TypeError, "t#{i}" if i == 4
        out << i
      rescue TypeError => e
        out << [:inner, e.message]
      ensure
        $log << [:li_ens, i]
      end
    rescue ArgumentError => e
      out << [:outer, e.message]
    end
  end
  [out, i]
end

def outer_ensure(x)
  begin
    [:outer_body, body_raise(x), ret_through(x)]
  ensure
    $log << [:outer_ens, x]
  end
end

r = []
r << body_raise(0) << body_raise(1) << guard(2)
r << ens_raise(0) << ens_raise(1)
r << ret_through(0) << ret_through(1) << ret_through(2)
r << ret_in_rescue_loop(2) << ret_in_rescue_loop(5) << ret_in_rescue_loop(3) << ret_in_rescue_loop(8)
r << retrying
r << with_else(0) << with_else(1)
r << resc_in_ens(0) << resc_in_ens(1) << resc_in_ens(2)
r << caught(0) << caught(1)
r << two_around(0) << two_around(1) << two_around(2)
r << loop_inside(7)
r << outer_ensure(1) << outer_ensure(0) << (begin; outer_ensure(2); rescue TypeError => e; [:through_outer, e.message]; end)
# the main program's own rescue around an ensure
top = begin
  begin
    raise IndexError, "top"
  ensure
    $log << :top_ens
  end
rescue IndexError => e
  [:top_rescued, e.message]
end
[r, top, $log, $!]
