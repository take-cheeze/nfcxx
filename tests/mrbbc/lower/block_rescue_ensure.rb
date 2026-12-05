# A rescue inside an ensure in a block: the body, the rescue clause and the ensure clause; next, break and return out of
# them; an unmatched error through the ensure clause; a value from each path.
$log = []
def each_try(xs)
  xs.map do |x|
    begin
      raise ArgumentError, "a#{x}" if x == 1
      raise TypeError, "t#{x}" if x == 2
      next :skipped if x == 3
      x * 10
    rescue ArgumentError => e
      $log << e.message
      next :nexted if x == 4
      :rescued
    ensure
      $log << x
    end
  end
end

def breaker(xs)
  xs.each do |x|
    begin
      break :broke if x == 2
      $log << [:body, x]
    rescue => e
      $log << e.message
    ensure
      $log << [:ens, x]
    end
  end
end

def returner(xs)
  xs.each do |x|
    begin
      return :ret_body if x == 3
      raise "r" if x == 2
    rescue
      return :ret_clause
    ensure
      $log << [:ret_ens, x]
    end
  end
  :none
end

def unmatched
  [1].each do |x|
    begin
      raise TypeError, "through"
    rescue ArgumentError
      $log << :wrong
    ensure
      $log << :ens_unmatched
    end
  end
rescue TypeError => e
  e.message
end

def raise_in_clause
  [1].each do |x|
    begin
      raise ArgumentError, "first"
    rescue ArgumentError
      raise TypeError, "second"
    ensure
      $log << :ens_clause
    end
  end
rescue TypeError => e
  e.message
end

[each_try([0, 1, 3, 5]), breaker([1, 2, 3]), returner([1, 2, 3]), returner([3]), unmatched, raise_in_clause, $log]
