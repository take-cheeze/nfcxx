# Method-level ensure fixtures: each method has one ensure clause over a body that completes, returns, or raises. The
# clause appends to $log, so each result shows that it ran. The test runs each one under CRuby and through mrbbc.
class EnsureFixtureError < StandardError
end

$log = ""

module Ens
  def self.body_value(raw)
    begin
      raw.to_s + "b"
    ensure
      $log = $log + "e"
    end
  end

  def self.ret_in_body(raw)
    begin
      return "r" + raw.to_s if raw
      "n"
    ensure
      $log = $log + "f"
    end
  end

  def self.raise_in_body(raw)
    begin
      raise EnsureFixtureError, "boom" if raw == "err"
      raw.to_s
    ensure
      $log = $log + "g"
    end
  end

  def self.clause_return(raw)
    begin
      return "body"
    ensure
      return "clause" if raw == "x"
    end
  end

  def self.caught(raw)
    raise_in_body(raw)
  rescue EnsureFixtureError => e
    "caught:" + e.message
  end
end
