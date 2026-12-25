# frozen_string_literal: true

# A protected class method may be called by the class that has it and its subclasses
class Base
  class << self
    def inherited(sub)
      sub.bump
      super
    end

    def compare(other) = other.index <=> index

    protected

    attr_reader :index

    def bump
      @@n ||= 0
      @index = (@@n += 1)
    end
  end
end
class One < Base; end
class Two < Base; end
p One.compare(Two), Two.compare(One), One.compare(One)
begin
  One.bump
rescue NoMethodError => e
  p e.class
end
class Other
  def self.try(k) = k.bump
end
begin
  Other.try(One)
rescue NoMethodError => e
  p e.class
end
