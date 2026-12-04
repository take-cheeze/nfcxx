module Setup
  def initialize(conf, *parts)
    @conf = conf
    @parts = parts
  end
end

class Unit
  include Setup
  def show
    [@conf, @parts]
  end
end

class Base
  def initialize(a, b = :dflt)
    @a = a
    @b = b
  end
end

class Derived < Base
  def initialize(*args)
    super(*args)
    @n = args.size
  end

  def show
    [@a, @b, @n]
  end
end

class Audio
  def spec
    [44100, 16]
  end
end

class APU
  def initialize(conf, cpu, rate, bits)
    @all = [conf, cpu, rate, bits]
  end
  attr_reader :all
end

audio = Audio.new
xs = [1, 2]
r = [Unit.new(*xs).show, Unit.new(:c, *xs, 3).show, Unit.new(*[:only]).show]
r << Derived.new(*[7]).show << Derived.new(*[7, 8]).show
r << APU.new(:conf, :cpu, *audio.spec).all
r << Object.new(*[]).class
r
