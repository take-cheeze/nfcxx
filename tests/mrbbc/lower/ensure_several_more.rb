# More of several ensures in one function (ensure_several.rb): three deep, a rescue around two ensures with retry, an else
# clause between them, a held break or next whose clause raises, a rescue in a clause, a return out of a while loop through
# two ensures, the same in a block (break and next through them, a block's return) and a GC-heavy clause.
$log = []

def three(x)
  begin
    begin
      begin
        return [:deep, x] if x == 1
        raise IndexError, "deep" if x == 2
        $log << :d
      ensure
        $log << :e3
      end
    ensure
      $log << :e2
    end
  ensure
    $log << :e1
  end
end

def retried
  tries = 0
  begin
    tries += 1
    begin
      $log << [:try, tries]
      begin
        raise "again" if tries < 3
      ensure
        $log << :i
      end
    ensure
      $log << :o
    end
  rescue
    retry
  end
  tries
end

def with_else(x)
  begin
    begin
      $log << :body
      raise ArgumentError if x == 1
    rescue ArgumentError
      $log << :rescue
    else
      $log << :else
    ensure
      $log << :e_in
    end
  ensure
    $log << :e_out
  end
end

def held_then_raise
  i = 0
  while true
    i += 1
    begin
      begin
        break
      ensure
        raise "clause #{i}" if i == 1
      end
    ensure
      $log << [:outer, i]
    end
  end
rescue => e
  [e.message, i]
end

def rescue_in_clause
  begin
    begin
      raise "body"
    ensure
      begin
        raise TypeError, "in clause"
      rescue TypeError => e
        $log << e.message
      end
    end
  ensure
    $log << :outer
  end
end

def loop_return
  n = 0
  while n < 10
    n += 1
    begin
      begin
        return n * 100 if n == 3
      ensure
        $log << [:a, n]
      end
    ensure
      $log << [:b, n]
    end
  end
  :no
end

def block_forms
  r = []
  r << [1, 2, 3].map do |v|
    begin
      begin
        next v * 10 if v == 2
        v
      ensure
        r << [:i, v]
      end
    ensure
      r << [:o, v]
    end
  end
  r << [5, 6, 7].each do |v|
    begin
      begin
        break v if v == 6
      ensure
        r << [:bi, v]
      end
    ensure
      r << [:bo, v]
    end
  end
  r
end

def gc_clause
  a = nil
  begin
    begin
      raise ArgumentError, "kept"
    ensure
      a = (1..200).map { |i| "s#{i}" * 3 }
    end
  ensure
    a = a.size
  end
rescue ArgumentError => e
  [e.message, a]
end

out = []
[0, 1, 2].each do |x|
  $log = []
  v = begin
    three(x)
  rescue => e
    [e.class, e.message]
  end
  out << [v, $log]
end
$log = []
out << [retried, $log]
[0, 1].each do |x|
  $log = []
  out << [with_else(x), $log]
end
$log = []
out << [held_then_raise, $log]
$log = []
out << [(begin; rescue_in_clause; rescue => e; [e.class, e.message]; end), $log]
$log = []
out << [loop_return, $log]
out << block_forms
out << gc_clause
out
