# Method-level rescue fixtures: each method has one rescue clause over a protected body that returns, raises through a
# call, or reads a local the body set. The test runs each one under CRuby and through mrbbc.
class RescueFixtureError < StandardError
end

module Probe
  def self.raiser(raw)
    raise ArgumentError if raw == "arg"
    raise TypeError if raw == "type"
    raise RescueFixtureError if raw == "user"
    raise RuntimeError if raw == "rt"
    raw
  end

  def self.plain(raw)
    return nil if raw.nil?
    raiser(raw)
  rescue ArgumentError, TypeError
    "rescued"
  end

  def self.broad(raw)
    return nil if raw.nil?
    raiser(raw)
  rescue StandardError
    "broad"
  end

  def self.user_only(raw)
    raiser(raw)
  rescue RescueFixtureError
    "user"
  end

  def self.computed(raw)
    x = raw.to_s
    return "none" if raw.nil?
    raiser(x)
  rescue ArgumentError
    x + "!"
  end
end
