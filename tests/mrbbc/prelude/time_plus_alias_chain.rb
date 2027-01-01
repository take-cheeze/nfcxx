# Time#+ kept under another name and called by a proxy's own + (Active Support's TimeWithZone)
# allow-core-redef
class Dur
  attr_reader :v
  def initialize(v) = @v = v
  def since(t) = t + @v
end
class Time
  def plus_with_duration(other)
    if Dur === other
      other.since(self)
    else
      plus_without_duration(other)
    end
  end
  alias_method :plus_without_duration, :+
  alias_method :+, :plus_with_duration
end
class TWZ
  def initialize(t) = @t = t
  def utc = @t
  def +(o)
    r = utc + o
    r.to_i
  end
end
t = Time.at(100)
p((t + 7).to_i); p((t + Dur.new(5)).to_i); p TWZ.new(t) + 3; p TWZ.new(t) + Dur.new(9)
