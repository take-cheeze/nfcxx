class Counter
  @@seen = {}
  @@total = 0
  def add(name)
    @@total += 1
    @@seen[name] = (@@seen[name] || 0) + 1
    @@seen
  end

  def total = @@total
  def self.total = @@total
end

class Loud < Counter
  def shout = add("loud")
end

Counter.new.add("a")
Loud.new.shout
[Counter.new.add("a"), Loud.new.total, Counter.total]
