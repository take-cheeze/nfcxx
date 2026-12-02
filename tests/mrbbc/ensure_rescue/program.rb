# Method-level rescue inside ensure fixtures: each method is `begin body; rescue X; h; ensure; e; end`, so the body runs under one
# protected call, the rescue clause under a second one, and the ensure clause runs once on every exit, with an error that no
# clause took (or one the rescue clause raised) pending. Each clause appends to $log, so the result shows the order they ran in.
# The test runs each one under CRuby and through mrbbc.
class EnsRescueError < StandardError
end

class EnsRescueOther < StandardError
end

$log = ""

module EnR
  def self.rescued(raw)
    begin
      $log = $log + "b"
      raise EnsRescueError, "boom" if raw == "err"
      raw.to_s
    rescue EnsRescueError => e
      $log = $log + "r"
      "caught:" + e.message
    ensure
      $log = $log + "e"
    end
  end

  def self.unmatched(raw)
    begin
      $log = $log + "b"
      raise EnsRescueOther, "other" if raw == "other"
      raw.to_s
    rescue EnsRescueError
      $log = $log + "r"
      "rescued"
    ensure
      $log = $log + "e"
    end
  end

  def self.rescue_raises(raw)
    begin
      $log = $log + "b"
      raise EnsRescueError, "boom" if raw == "err"
      raw.to_s
    rescue EnsRescueError
      $log = $log + "r"
      raise EnsRescueOther, "again"
    ensure
      $log = $log + "e"
    end
  end

  def self.ret_body(raw)
    begin
      $log = $log + "b"
      return "ret:" + raw.to_s if raw == "ok"
      raise EnsRescueError, "boom" if raw == "err"
      "end"
    rescue EnsRescueError
      "rescued"
    ensure
      $log = $log + "e"
    end
  end

  def self.ret_rescue(raw)
    begin
      $log = $log + "b"
      raise EnsRescueError, "boom" if raw == "err"
      raw.to_s
    rescue EnsRescueError
      $log = $log + "r"
      return "rr:" + raw.to_s
    ensure
      $log = $log + "e"
    end
  end

  def self.swallow(raw)
    begin
      $log = $log + "b"
      raise EnsRescueOther, "other" if raw == "other"
      raw.to_s
    rescue EnsRescueError
      "rescued"
    ensure
      $log = $log + "e"
      return "swallowed" if raw == "other"
    end
  end

  def self.multi(raw)
    begin
      raise ArgumentError, "arg" if raw == "err"
      raise EnsRescueError, "boom" if raw == "other"
      raw.to_s
    rescue EnsRescueError, ArgumentError => e
      $log = $log + "r"
      "multi:" + e.message
    ensure
      $log = $log + "e"
    end
  end

  def self.two_clauses(raw)
    begin
      $log = $log + "b"
      raise ArgumentError, "arg" if raw == "err"
      raise EnsRescueOther, "other" if raw == "other"
      raw.to_s
    rescue EnsRescueError
      $log = $log + "x"
      "first"
    rescue ArgumentError => e
      $log = $log + "y"
      "second:" + e.message
    ensure
      $log = $log + "e"
    end
  end

  def self.missing_class(raw)
    begin
      $log = $log + "b"
      raise EnsRescueError, "boom" if raw == "err"
      raw.to_s
    rescue NoSuchEnsClass, EnsRescueError
      "rescued"
    ensure
      $log = $log + "e"
    end
  end

  def self.bare(raw)
    begin
      raise "rt" if raw == "rt"
      raw.to_s
    rescue => e
      "bare:" + e.message
    ensure
      $log = $log + "e"
    end
  end

  def self.nested_if(raw)
    begin
      if raw == "err"
        raise EnsRescueError, "boom"
      else
        raw.to_s
      end
    rescue EnsRescueError
      if raw == "err" then "yes" else "no" end
    ensure
      $log = $log + "e"
    end
  end

  def self.normal(raw)
    begin
      $log = $log + "b"
      raw.to_s + "n"
    rescue EnsRescueError
      "rescued"
    ensure
      $log = $log + "e"
    end
  end
end
