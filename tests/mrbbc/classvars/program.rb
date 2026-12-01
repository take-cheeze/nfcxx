# Class variables of a class's own methods (self is the class), defined?(@@x), ||= on a class variable, and Hash#to_a.
class CvFixture
  @@count = 0

  def self.bump
    @@count = @@count + 1
  end

  def self.count
    @@count
  end

  def self.lazy
    @@lazy ||= "set"
  end

  def self.count_defined
    defined?(@@count) ? "yes" : "no"
  end

  def self.lazy_defined
    defined?(@@lazy) ? "yes" : "no"
  end

  def self.missing
    @@missing
  end
end
