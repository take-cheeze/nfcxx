# frozen_string_literal: true

# class_eval of a singleton class value and of a class, in a program that adds Kernel#class_eval (ActiveSupport's
# core_ext/kernel/singleton_class.rb): Module's own comes first
module Kernel
  def class_eval(*args, &block)
    singleton_class.class_eval(*args, &block)
  end
end
class Gen
  def class_eval = yield(self)
end
class Base
  def self.column = @column
  def self.column=(value)
    @column = value
  end
  def self.real_column=(value)
    @column = "real #{value}"
  end
  singleton_class.class_eval do
    alias_method :_column=, :column=
    private :_column=
    alias_method :column=, :real_column=
    def made = :made
    attr_accessor :extra
    define_method(:dm) { :dm }
  end
  def self.set(value) = self._column = value
end
Base.column = 1
p Base.column, Base.set(3), Base.column, Base.made, Base.dm
Base.extra = 5
p Base.extra
begin
  Base._column = 2
rescue NoMethodError => e
  p e.class
end
Base.class_eval { def inst = :inst }
p Base.new.inst
o = Object.new
o.class_eval { def only = :only }
p o.only, Gen.new.class_eval { |g| g.class }
o.singleton_class.class_eval { def two = :two }
p o.two
sc = Base.singleton_class
sc.class_eval { def later = :later }
p Base.later
