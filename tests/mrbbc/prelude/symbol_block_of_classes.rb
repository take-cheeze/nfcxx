# frozen_string_literal: true

# &:name on classes and modules: their singleton methods, the program's of Module, method_missing, and what none has
module Plain
  def self.valid_options = [:a]
end

module Accessor
  class << self
    attr_accessor :valid_options
  end
  self.valid_options = %i[b c]
end

class Sub
  extend Plain
  def self.valid_options = %i[d]
end

class Child < Sub
end

class Base # (a method of the name with arguments, as ActiveRecord's Association.valid_options)
  def self.valid_options(more) = more + [Plain, Accessor, Sub, Child].flat_map(&:valid_options)
end

class Module
  def shout = name.upcase
end

class Any
  def self.method_missing(name, *args) = [:missing, name, args]
  def self.respond_to_missing?(*) = true
end

p Base.valid_options([:z]), [Plain, Sub].map(&:shout), [Any].map(&:anything)
begin
  [Plain].each(&:nothing_like_it)
rescue NoMethodError => e
  p e.class
end
begin
  [Object.new].each(&:nothing_like_it)
rescue NoMethodError => e
  p e.class
end
