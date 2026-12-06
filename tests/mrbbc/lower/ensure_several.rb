# Several ensures in one method, block or the main program (nested mode's several_ensures): sequential ones and nested ones
# (an ensure in another's body or clause, an ensure inside a rescue inside an ensure), on the normal exit, a raise, a return, a
# break and a next, with the clauses run innermost first and once each.
$log = []

def seq(x)
  begin
    $log << :a
    return :ret_a if x == 1
    raise ArgumentError, "a" if x == 2
  ensure
    $log << :ea
  end
  begin
    $log << :b
    return :ret_b if x == 3
    raise TypeError, "b" if x == 4
  ensure
    $log << :eb
  end
  :done
end

def nested(x)
  begin
    $log << :outer
    begin
      $log << :inner
      return :ret_inner if x == 1
      raise ArgumentError, "inner" if x == 2
    ensure
      $log << :einner
    end
    return :ret_outer if x == 3
    :fell
  ensure
    $log << :eouter
  end
end

def in_clause(x)
  begin
    $log << :body
    raise "body" if x == 1
    :value
  ensure
    begin
      $log << :clause
      return :clause_ret if x == 2
    ensure
      $log << :clause_ensure
    end
  end
end

def loops
  r = []
  i = 0
  while i < 6
    i += 1
    begin
      begin
        next if i == 2
        break if i == 5
        r << i
      ensure
        r << -i
      end
    ensure
      r << i * 10
    end
  end
  r
end

def rescue_inside(x)
  begin
    begin
      begin
        raise ArgumentError, "x" if x == 1
        raise TypeError, "t" if x == 2
      ensure
        $log << :inner
      end
    rescue ArgumentError
      $log << :rescued
    end
  ensure
    $log << :outer
  end
  :after
end

def blk_each
  r = []
  [1, 2, 3, 4].each do |v|
    begin
      next if v == 2
      begin
        break if v == 4
        r << v
      ensure
        r << :e1
      end
    ensure
      r << :e2
    end
  end
  r
end

def blk_return
  [1, 2].each do |v|
    begin
      begin
        return [:from_block, v]
      ensure
        $log << :b_inner
      end
    ensure
      $log << :b_outer
    end
  end
  :not_here
end

def clause_raises
  begin
    begin
      return :ignored
    ensure
      raise ArgumentError, "from clause"
    end
  ensure
    $log << :outer_after_raise
  end
end

def override
  begin
    begin
      raise "lost"
    ensure
      return :overridden
    end
  ensure
    $log << :ov
  end
end

out = []
[0, 1, 2, 3, 4].each do |x|
  $log = []
  v = begin
    seq(x)
  rescue => e
    [e.class, e.message]
  end
  out << [:seq, x, v, $log]
end
[0, 1, 2, 3].each do |x|
  $log = []
  v = begin
    nested(x)
  rescue => e
    [e.class, e.message]
  end
  out << [:nested, x, v, $log]
end
[0, 1, 2].each do |x|
  $log = []
  v = begin
    in_clause(x)
  rescue => e
    [e.class, e.message]
  end
  out << [:in_clause, x, v, $log]
end
out << loops
[0, 1, 2].each do |x|
  $log = []
  v = begin
    rescue_inside(x)
  rescue => e
    [e.class, e.message]
  end
  out << [:rescue_inside, x, v, $log]
end
out << blk_each
$log = []
out << [blk_return, $log]
$log = []
out << [(begin; clause_raises; rescue => e; [e.class, e.message]; end), $log]
$log = []
out << [override, $log]
# the main program's own
$log = []
k = 0
while k < 3
  k += 1
  begin
    begin
      next if k == 1
      $log << k
    ensure
      $log << :m1
    end
  ensure
    $log << :m2
  end
end
begin
  $log << :s1
ensure
  $log << :s2
end
out << $log
out
