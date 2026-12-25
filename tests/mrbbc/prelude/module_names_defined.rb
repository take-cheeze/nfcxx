# frozen_string_literal: true

# private, public and private_constant of a splat, in a program with accessors of those names (fileutils.rb beside public_suffix's
# Struct.new(:private)); a class that defines its own private keeps it
class Rule
  attr_reader :private, :public
  def initialize = (@private = 1; @public = 2)
end
Entry = Struct.new(:type, :private_constant, :protected)
p Rule.new.private, Rule.new.public, Entry.new(1, 2, 3).private_constant

module Verbose
  names = %w[one two]
  names.each { |name| define_method(name) { name } }
  private(*names)
  def call = one + two
  extend self
  class << self
    public(*%i[one])
  end
  A = 1
  B = 2
  LIST = [:A, :B].freeze
  private_constant(*LIST)
end
p Verbose.call, Verbose.one, Verbose.instance_methods.sort
begin
  Verbose.two
rescue NoMethodError => e
  p e.class
end
begin
  Verbose::A
rescue NameError => e
  p e.message
end

class Own
  def self.private(*names) = p([:own, names])
  NAMES = %i[a b].freeze
  def a = 1
  private(*NAMES)
end
p Own.new.a
