# The reflective sites' fixture (tests/mrbbc/world_dump/run.sh): sends of names known at run time in method bodies, some
# run by the boot and some only after the entry, Game#main_loop.
class Game
  def main_loop
    handle("down")
    each_key { |k| k }
    poke(:on_left)
    puts method(["on_", "up"].join).call
  end

  def handle(key); send("on_#{key}"); end
  def each_key; %w[up down].each { |k| yield __send__(:"on_#{k}") }; end
  def poke(*args); public_send(*args); end
  def on_up; "u"; end
  def on_down; "d"; end
  def on_left; "l"; end
  def on_right; "r"; end
end

game = Game.new
game.handle("up")
puts "before"
game.main_loop
puts "after"
