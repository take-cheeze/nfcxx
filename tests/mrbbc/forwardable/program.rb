# frozen_string_literal: true

# Forwardable's delegators: each is a Proc that forwardable.rb evaluates from a string (tests/bc2cpp/mrbbc_forwardable.rb)
require 'forwardable'

class Queue2
  extend Forwardable
  def_delegators :@items, :size, :each, :push, :[]
  def_delegator :@items, :shift, :take
  def_delegator 'self.class', :name, :label
  instance_delegate %i[first last] => :items
  def initialize(*items) = @items = items

  private

  def items = @items
end

class Twin
  extend Forwardable
  def_delegators :@items, :size, :each
  def initialize = @items = { a: 1 }
end

queue = Queue2.new(1, 2, 3)
p queue.size, queue.push(4).size, queue.take, queue[0], queue.label, queue.first, queue.last
queue.each { |x| p x }
Twin.new.each { |k, v| p [k, v] }
p Twin.new.size, Queue2.instance_methods(false).sort
begin
  queue.items
rescue NoMethodError
  p :private
end
