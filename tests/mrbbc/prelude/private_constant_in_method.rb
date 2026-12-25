# frozen_string_literal: true

# private_constant on self in a class method and in a block (ActiveRecord's initialize_generated_modules), in a class with a
# method_missing of its own
class Base
  class Methods < Module; end
  def self.method_missing(name, *args) = name.to_s.start_with?("find") ? [name, args] : super
  def self.respond_to_missing?(name, priv = false) = name.to_s.start_with?("find") || super
  def self.setup
    @methods = const_set(:Generated, Methods.new)
    private_constant :Generated
    include @methods
    @methods.define_method(:gen) { :gen }
    @methods
  end
  def self.hide(*names) = private_constant(*names)
  def self.inside = const_get(:Generated)
end
class Model < Base
  A = 1
  B = 2
  setup
  hide :A, :B
  p Generated.class
end
p Model.new.gen, Model.find_by_x(1), Model.inside.equal?(Model.inside)
%i[Generated A B].each do |name|
  Model.const_get(name) && p(name)
end
begin
  Model::Generated
rescue NameError => e
  p e.message
end
begin
  Model::A
rescue NameError => e
  p e.message
end
begin
  Model.new.instance_eval { private_constant :A }
rescue NoMethodError => e
  p e.class
end
