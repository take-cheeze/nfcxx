# frozen_string_literal: true

# a self call of a name that only a computed define_method gives, in a program with a method_missing (ActiveRecord::Encryption::Config)
class Ghost
  def method_missing(name, *args) = name == :boo ? [:boo, args] : super
  def respond_to_missing?(name, priv = false) = name == :boo || super
  def try = boo(1)
end
p Ghost.new.try
class Config
  def sha=(value)
    if value && has_primary?
      p :has
    end
  end
  %w(salt primary).each do |key|
    define_method("has_#{key}?") { instance_variable_get(:"@#{key}") }
    define_method(key) { public_send("has_#{key}?") or raise ArgumentError, "missing #{key}" }
  end
end
c = Config.new
c.sha = true
c.instance_variable_set(:@primary, 3)
c.sha = true
p c.primary
