class Game
  def frame
    frame_helper
  end

  def self.frame = 100

  def frame_helper = 42
  def unused = 9
end

class Override < Game
  def frame = 20
end

[Game.new, Override.new]
