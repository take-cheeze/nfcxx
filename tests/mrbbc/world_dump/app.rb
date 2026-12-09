# The world dump's fixture (tests/mrbbc/world_dump/run.sh): a boot that defines classes, mixins, constants and methods (some
# at run time, through define_method, alias and a reflective send), then calls its entry, Game#main_loop.
module Greeter
  def greet; "hello #{name}"; end
end

class Game
  include Greeter
  SPEED = 3
  TITLE = "demo"
  attr_reader :name
  def initialize(name); @name = name; end
  def main_loop; tick; end
  def tick; greet; end
  alias step tick
  def self.boot; new("x"); end
  %w[up down].each { |d| define_method("key_#{d}") { d } }
end

class String
  def shout; upcase; end
end

Settings = Struct.new(:width, :height)
game = Game.boot
puts game.send(ARGV.fetch(0, "tick").to_sym)
puts "before"
game.main_loop
puts "after"
