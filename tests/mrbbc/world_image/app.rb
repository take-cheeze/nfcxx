# The world image's fixture (tests/mrbbc/world_image/run.sh): a boot that builds classes, mixins, methods (def, define_method
# with a captured variable, alias, attr_*, a run-time attr, singleton methods), constants of literal and object values (a
# Hash of Arrays, an Array shared twice, a Bignum, a Range, a Struct instance, a frozen String), globals, class-level and
# object instance variables, and a reopened builtin class; it prints during the boot, then its last expression calls the
# entry, Game#main_loop, with an argument. Run from the image, the program prints what the entry prints, and nothing of the
# boot.
module Greeter
  def greet = "hello #{name}"
end

module Scoring
  def bump(n) = @score += n
end

class Game
  include Greeter
  include Scoring
  SPEED = 3
  TITLE = "demo".freeze
  SHARED = [1, 2]
  BOTH = [SHARED, SHARED]
  TABLE = { up: [0, -1], down: [0, 1], "name" => :sym, 1.5 => nil }
  BIG = 2**70
  SPAN = (1...10)
  attr_reader :name, :log
  attr_accessor :score

  def initialize(name)
    @name = name
    @score = 0
    @log = []
  end

  def main_loop(times)
    method_name = :greet
    puts send(method_name)
    times.times { |i| tick(i) }
    puts greet, step(9), key_up, key_down, "#{name.shout} #{score}"
    puts BOTH[0].equal?(BOTH[1]), BOTH.inspect, TABLE.inspect, BIG, SPAN.to_a.size, TITLE.frozen?
    puts CONFIG.width * CONFIG.height, CONFIG.inspect, Point.new(3, 4).dist
    puts $registry.inspect, Game.count, Game.levels.inspect, @log.inspect, @extra.inspect
    puts Game.respond_to?(:boot), colour, "argv #{ARGV.inspect} boot #{BOOT_ARGS.inspect}"
    SHARED << 3
    puts BOTH.inspect
    score
  end

  def tick(i)
    bump(SPEED)
    @log << i
    greet
  end
  alias step tick

  def self.boot = new("x")

  %w[up down].each { |d| define_method("key_#{d}") { "key #{d}" } }
  class << self
    attr_accessor :count

    def levels = @levels ||= [1, 2, 3]
  end
end

class String
  def shout = upcase + "!"
end

Settings = Struct.new(:width, :height)
CONFIG = Settings.new(640, 480)
Point = Struct.new(:x, :y) do
  def dist = Math.sqrt(x * x + y * y)
end
class Game
  %w[colour].each { |n| attr_accessor n.to_sym }
end
$registry = { "game" => Game, "count" => 1 }
BOOT_ARGS = ARGV.dup
game = Game.boot
game.colour = "red"
game.instance_variable_set(:@extra, [game.name, Game::SHARED])
Game.count = 7
Game.levels
puts "booting #{game.greet}"
game.main_loop(4)
