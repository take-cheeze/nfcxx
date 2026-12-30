# What ActiveRecord does for a model's attributes, in small: each attribute method is compiled once into a shared module and
# given to a model's generated module by define_method of its UnboundMethod (ActiveSupport::CodeGenerator).
CACHE = Module.new
CACHE.module_eval do
  def id; _read_attribute("id"); end
  def title; _read_attribute("title"); end
  def title=(value); _write_attribute("title", value); end
  def body; _read_attribute("body"); end
  def rank; _read_attribute("rank"); end
end

class Base
  def initialize = (@attrs = { "id" => 7, "title" => "t", "body" => "b", "rank" => 3 })
  def _read_attribute(name) = @attrs[name]
  def _write_attribute(name, value) = (@attrs[name] = value)

  def self.attributes(*names)
    generated = Module.new
    include(generated)
    names.each { |name| generated.define_method(name, CACHE.instance_method(name)) }
  end
end

# (a method_missing in the program, as Rails has: self calls are lowered as lookups, which the link's prediction checks)
class Ghost
  def method_missing(name, *) = "ghost #{name}"
  def respond_to_missing?(*) = true
end
