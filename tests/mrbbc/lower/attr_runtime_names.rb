# attr_reader, attr_writer and attr_accessor of names known only at run time (optcarrot's Config defines one reader per
# option of a constant Hash): in a block of a class body, with a splat in the body, with Strings, and in a class method.
class Config
  OPTIONS = {
    emulation: { frames: { default: 0 }, loglevel: { default: 1 } },
    misc: { quiet: { shortcut: true }, title: { default: "t" } },
  }
  DEFAULTS = {}
  OPTIONS.each_value do |opts|
    opts.each do |id, opt|
      next if opt[:shortcut]
      DEFAULTS[id] = opt[:default]
      attr_reader id
    end
  end
  WRITERS = [:speed, "depth"]
  attr_writer(*WRITERS)
  %w(left right).each { |n| attr_accessor n }

  def initialize
    @frames = 3
    @loglevel = 2
  end

  # self calls of the run-time readers
  def report
    [frames, loglevel, title, @speed, @depth]
  end
end

class Sub < Config
  def initialize
    super
    @title = "sub"
  end
end

class Pt
  def self.fields(*names)
    names.each { |f| attr_accessor f }
  end
  fields :x, :y

  def initialize(x, y)
    self.x = x
    self.y = y
  end

  def sum = x + y
end

c = Config.new
c.speed = 10
c.depth = 20
c.left = :l
r = (c.right = 5)
s = Sub.new
p1 = Pt.new(3, 4)
p1.x += 10
names = [:frames, :loglevel]
res = [c.frames, c.loglevel, c.title, c.report, c.left, c.right, r, s.title, s.frames, s.report, p1.sum, p1.x,
       names.map { |n| c.__send__(n) }, c.__send__("left"), c.__send__(:"right=", 7), c.right,
       c.respond_to?(:frames), c.respond_to?(:quiet), Config::DEFAULTS]
res
