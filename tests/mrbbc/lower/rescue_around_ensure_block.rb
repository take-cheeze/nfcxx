# A rescue around an ensure in a block (see rescue_around_ensure.rb for methods): a raise in the ensure's body reaching the
# rescue after the clause, a raise in the clause, next, break and a return from the block through the clause, retry, and a
# rescue inside the ensure with the rescue around both. Also an ensure inside a rescue inside a block's ensure (the block's
# ensure in the method that yields).
$log = []

def each_raise
  [0, 1, 2].map do |x|
    begin
      $log << [:b, x]
      raise ArgumentError, "a#{x}" if x == 1
      x * 10
    ensure
      $log << [:be, x]
    end
  rescue ArgumentError => e
    $log << [:br, e.message, $!.message]
    :rescued
  end
end

def each_ens_raise
  [0, 1].map do |x|
    begin
      raise ArgumentError, "body" if x == 1
      $log << :beb
    ensure
      raise IndexError, "ens#{x}"
    end
  rescue IndexError, ArgumentError => e
    [e.class, e.message]
  end
end

def each_jumps
  out = []
  [1, 2, 3, 4, 5].each do |x|
    begin
      next if x == 1
      break if x == 4
      raise TypeError, "t" if x == 3
      out << x
    ensure
      $log << [:je, x]
    end
  rescue TypeError
    out << :t
  end
  out
end

def each_return
  [1, 2, 3].each do |x|
    begin
      return [:returned, x] if x == 2
    ensure
      $log << [:re, x]
    end
  rescue ArgumentError
    :never
  end
  :not_returned
end

def each_retry
  tries = 0
  [:a].map do |s|
    tries += 1
    begin
      raise ArgumentError, "again" if tries < 3
      [s, tries]
    ensure
      $log << [:rte, tries]
    end
  rescue ArgumentError
    retry
  end
end

def each_resc_in_ens
  [0, 1, 2].map do |x|
    begin
      raise ArgumentError, "in" if x == 1
      raise TypeError, "out" if x == 2
      :ok
    rescue ArgumentError => e
      [:inner, e.message]
    ensure
      $log << [:rie, x]
    end
  rescue TypeError => e
    [:outer, e.message]
  end
end

def yielder
  yield
ensure
  $log << :yielder_ens
end

def nested
  yielder do
    begin
      begin
        raise ArgumentError, "deep"
      ensure
        $log << :deep_ens
      end
    rescue ArgumentError => e
      $log << [:deep_rescued, e.message]
    end
    :nested_ok
  end
end

def nested_return
  yielder do
    begin
      begin
        return :from_deep
      ensure
        $log << :deep_ret_ens
      end
    rescue ArgumentError
      :never
    end
  end
  :after
end

r = [each_raise, each_ens_raise, each_jumps, each_return, each_retry, each_resc_in_ens, nested, nested_return]
[r, $log, $!]
