# A self call of new (Class#new of self) in a class method, with keyword arguments, positional ones, a splat and none,
# as rpg-maker-clone's Game::MoveRoute.from_page does (`new(cmds, repeat: route[:repeat], skippable: ...)`).
class Route
  def initialize(cmds, repeat: false, skip: true)
    @s = [cmds, repeat, skip]
  end

  def s
    @s
  end

  def self.from(list)
    new(list, repeat: true)
  end

  def self.plain(x)
    new(x)
  end

  def self.spread(args)
    new(*args)
  end

  def self.forward(x, **kw)
    new(x, **kw)
  end

  def copy
    self.class.from(@s[0])
  end
end

class Empty
  def self.make
    new
  end
end
r = [Route.from([1]).s, Route.plain(2).s, Route.new(3, skip: false).s, Route.from(4).copy.s, Route.spread([5]).s,
 Route.forward(6, skip: false, repeat: true).s, Route.forward(7).s, Empty.make.class]
r
