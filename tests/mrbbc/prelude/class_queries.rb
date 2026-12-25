# a class's own queries
# a class variable belongs to the class or module the code is written in, not to self's class
class Config
  def initialize = @@options ||= {}
  def options = @@options
  def []=(key, value)
    @@options[key] = value
  end
  def known?(key) = defined?(@@options) ? @@options.key?(key) : :none
  def self.names = @@names ||= []
  class << self
    def reset = @@options = {}
    def later? = defined?(@@later) ? true : false
  end
  def each_key = @@options.each { |key, _| yield key, @@options.size }
end

class EngineConfig < Config
end

module Registry
  @@items = [:first]
  def register(item) = @@items << item
  def self.items = @@items
end

class Store
  include Registry
  def list = @@items
  def label = "store"
end

class String
  @@tags = 0
  def tag! = @@tags += 1
end

module Outer
  @@level = :outer
  class Inner
    def level = defined?(@@level) ? @@level : :none
  end
end

out = []
engine = EngineConfig.new
engine[:a] = 1
out << Config.new.options << engine.known?(:a) << EngineConfig.class_variables(false) << Config.class_variables
EngineConfig.names << :x
out << Config.names
Store.new.register(:second)
out << Registry.items << Store.new.list
"a".tag!
out << "b".tag!
out << Outer::Inner.new.level << Config.later?
engine.each_key { |key, size| out << [key, size] }
EngineConfig.reset
out << Config.new.options
class Missing
  def read = @@nothing
end
class MissingChild < Missing
end
begin
  MissingChild.new.read
rescue NameError => e
  out << e.message
end
p out
