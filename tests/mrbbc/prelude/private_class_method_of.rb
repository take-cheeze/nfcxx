# frozen_string_literal: true

# private_class_method of a class that a module's hook receives (Singleton.included)
module Lone
  class << self
    def included(klass)
      super
      klass.private_class_method :new, :allocate
      klass.private_class_method(*%i[helper])
      klass.extend(Access)
    end
  end

  module Access
    def instance = @instance ||= new
    def ask = helper
  end
end
class Free
  def self.helper = :parent
end
class Only < Free
  include Lone
  def hi = :hi
end
p Only.instance.hi, Only.instance.equal?(Only.instance), Only.ask, Free.helper, Free.new.class
[-> { Only.new }, -> { Only.allocate }, -> { Only.helper }, -> { 3.private_class_method(:x) }, -> { Only.private_class_method(:nope) }].each do |call|
  call.call
  p :ran
rescue NameError => e
  p e.class
end
class Hid
  class << self
    private :allocate
    def make = allocate
  end
end
p Hid.make.class, Free.allocate.class, Hid.new.class
begin
  Hid.allocate
rescue NoMethodError => e
  p e.class
end
