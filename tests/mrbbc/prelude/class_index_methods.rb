# [] and []= that a class or a module defines on itself, with and without an op-assignment
module Cache
  @cache = {}
  class << self
    def [](key) = @cache[key]

    def []=(key, value)
      @cache[key] = value
    end
  end
end
Cache[:a] = 1
p Cache[:a], (Cache[:b] ||= 5), (Cache[:b] ||= 6)
Cache[:b] += 1
p Cache[:b]
class Settings
  def self.[]=(key, value)
    (@values ||= []) << [name, key, value]
  end

  def self.values = @values
end
class Sub < Settings; end
Settings["x"] = 1
Sub["y"] = 2
p Settings.values, Sub.values
begin
  Object[1] = 2
rescue NoMethodError => e
  puts e.class
end
