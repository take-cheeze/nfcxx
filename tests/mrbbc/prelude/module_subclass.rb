# frozen_string_literal: true

# instances of a subclass of Module are modules: include, define_method and attr_* in initialize, ivars of the module, the
# class's own methods and hooks (ActiveModel's AcceptsMultiparameterTime and InstanceMethodsOnActivation, SnakyHash::Snake)
class Accepts < Module
  module InstanceMethods
    def cast(value) = value.is_a?(Hash) ? from_hash(value) : super(value)
  end

  def initialize(defaults: {})
    include InstanceMethods

    define_method(:from_hash) do |values|
      defaults.each { |k, v| values[k] ||= v }
      values.sort.map(&:last)
    end
    private :from_hash
  end
end

class Base
  def cast(value) = "base #{value}"
end

class Date2 < Base
  include Accepts.new(defaults: { 4 => 0 })
end
p Date2.new.cast({ 1 => 7, 2 => 8 }), Date2.new.cast(3)
p Date2.ancestors.size, Date2.include?(Accepts::InstanceMethods)

class Snake < Module
  def initialize(key_type: :string)
    super()
    @key_type = key_type
    @seen = []
  end
  attr_reader :key_type, :seen

  def included(base)
    super
    @seen << base
    base.extend(self)
  end

  def matches?(name) = @key_type.to_s == name

  def generate(name)
    return if method_defined?(name)
    define_method(name) { |*args| [name, args, @key_type] }
  end
end
SYMBOLS = s = Snake.new(key_type: :symbol)
s.generate(:one)
s.generate(:one)
class Holder
  include SYMBOLS
  def initialize = @key_type = :mine
end
p Holder.new.one(1), Holder.one(2), s.seen, s.matches?("symbol"), s.key_type
p s.class, s.is_a?(Module), s.is_a?(Snake), s.is_a?(Class), Snake === s, Module === s, s.instance_of?(Snake), s.kind_of?(Object)
p s.name, s.instance_methods.sort, Snake.superclass, Snake.instance_methods(false).sort
p s.respond_to?(:generate), s.respond_to?(:one), s.instance_variables
p Holder.include?(s), Holder.new.is_a?(s), s === Holder.new

class Attrs < Module
  def initialize(attribute)
    attr_reader attribute
    define_method("#{attribute}=") { |v| instance_variable_set("@#{attribute}", "<#{v}>") }
    attr_accessor :"#{attribute}_confirmation", :"#{attribute}_challenge"
    alias_method :secret, attribute if attribute == :password
  end
end
class User
  include Attrs.new(:password)
end
u = User.new
u.password = "x"
u.password_confirmation = "y"
p u.password, u.secret, u.password_confirmation, u.password_challenge

class Plain < Module; end
x = Plain.new
p x.class, x.name, x.instance_methods
begin
  Plain.new(1)
rescue ArgumentError => e
  p e.message
end
begin
  s.nothing
rescue NoMethodError => e
  p e.class
end
GEN = Plain.new
p GEN.name, GEN
class Plain
  LOCK = 3
  def lock = LOCK
  def eql_class?(o) = self.class == o.class
end
p GEN.lock, GEN.eql_class?(x), GEN.eql_class?(Module.new)

# (ActiveModel's LazilyDefineAttributes: the methods are defined at the first call)
class Lazy < Module
  def initialize(attributes) = @attributes = attributes.map(&:to_s)
  attr_reader :attributes
  protected :attributes

  def included(klass)
    @lock = Mutex.new
    mod = self
    define_method(:respond_to_missing?) do |name, priv = false|
      mod.define_on(klass)
      super(name, priv) || mod.matches?(name)
    end
    define_method(:method_missing) do |name, *args, &block|
      mod.define_on(klass)
      mod.matches?(name) ? send(name, *args, &block) : super(name, *args, &block)
    end
  end

  def matches?(name) = @attributes.include?(name.to_s.chomp("="))

  def define_on(_klass)
    @lock&.synchronize do
      return unless @lock
      attr_reader(*@attributes)
      attr_writer(*@attributes)
      remove_method :respond_to_missing?
      remove_method :method_missing
      @lock = nil
    end
  end

  def ==(other) = self.class == other.class && attributes == other.attributes
end
class Terms
  include Lazy.new([:terms, :eula])
end
t = Terms.new
p t.respond_to?(:terms)
t.eula = 4
p t.eula, t.terms, Lazy.new([:a]) == Lazy.new(["a"]), Lazy.new([:a]) == Lazy.new([:b])

class WithBlock < Module
  def initialize(&block)
    super
  end
end
b = WithBlock.new { def hi = :hi }
p Class.new { include b }.new.hi
p Plain.new { def ho = :ho }.instance_methods
