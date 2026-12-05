# An ensure with further rescues in one method or block: a rescue in the ensure's body (caught, or going on through the
# ensure clause), a rescue in the ensure clause (the pending error still re-raised), a rescue inside a rescue inside an ensure
# (in its body and in its clause), rescues before and after the ensure, and return, break and next across them.
$log = []
class Lock < StandardError; end

def with_lock(mode)
  file =
    begin
      raise Lock, "locked" if mode == :fail_open
      raise TypeError, "bad" if mode == :type
      :file
    rescue Lock
      nil
    end
  return [:no_file, $log.size] if !file
  $log << [:locked, mode]
  raise ArgumentError, "inside" if mode == :raise
  :done
ensure
  $log << [:unlock, mode, file]
end

def guard(mode)
  with_lock(mode)
rescue => e
  [e.class, e.message]
end

def close_quietly(fail_close, fail_body)
  raise ArgumentError, "body" if fail_body
  :body_ok
ensure
  begin
    raise Lock, "close" if fail_close
    $log << :closed
  rescue StandardError => e
    $log << [:close_failed, e.message]
  end
end

def guard_close(fc, fb)
  close_quietly(fc, fb)
rescue => e
  [:through, e.message]
end

def accept(x)
  begin
    a = begin
      raise IndexError, "inner#{x}" if x == 1
      :a
    rescue IndexError => e
      e.message
    end
    raise ArgumentError, "outer#{x}" if x == 2
    [a, :ok]
  rescue ArgumentError => e
    begin
      raise TypeError, "in clause" if x == 2
    rescue TypeError => e2
      $log << [:clause_inner, e2.message, e.message]
    end
    [:rescued, e.message]
  ensure
    $log << [:accept_ens, x]
  end
end

def before_after(x)
  v = begin
    raise "first" if x.odd?
    :even
  rescue
    :odd
  end
  begin
    return [v, :early] if x == 4
    w = x * 2
  ensure
    $log << [:mid, x]
  end
  begin
    raise "last" if x > 4
    [v, w]
  rescue => e
    [v, e.message]
  end
end

def blocky(xs)
  xs.map do |x|
    begin
      y = begin
        raise IndexError, "i#{x}" if x == 1
        x
      rescue IndexError
        -1
      end
      next :n if x == 2
      break [:b, x] if x == 3
      raise ArgumentError, "a#{x}" if x == 4
      y
    rescue ArgumentError => e
      e.message
    ensure
      $log << [:blk_ens, x]
    end
  end
end

def looped
  out = []
  [1, 2, 3].each do |i|
    begin
      begin
        raise "skip" if i == 2
        out << i
      rescue
        out << :skipped
      end
      return out if i == 3
    ensure
      $log << [:loop_ens, i]
    end
  end
  :never
end

[guard(:ok), guard(:fail_open), guard(:type), guard(:raise), guard_close(false, false), guard_close(true, false), guard_close(true, true), accept(0), accept(1), accept(2), before_after(1), before_after(2), before_after(4), before_after(6), blocky([0, 1, 2]), blocky([1, 3, 0]), blocky([4]), looped, $log]
