# Native methods called with keyword arguments (tests/bc2cpp/mrbbc_native_kwargs.rb): Gauge is defined natively
# (driver.cpp), and its C functions take the keywords as mruby's C API gives them to a function whose mrb_get_args has no
# ':': a Hash, the last argument. initialize, level, configure and new are the native names (as rpg-maker-clone's closed
# world has `new` and `initialize` among its natives).
g = Gauge.new(3, color: "red", max: 9)
puts g.level
puts g.option(:color)
puts g.option(:max)
r = g.configure(7, mode: :fast)
puts "#{r[0]} #{r[1][:mode]}"
r = g.configure(8)
puts "#{r[0]} #{r[1].nil?}"
opts = { mode: :slow }
r = g.configure(9, **opts)
puts "#{r[0]} #{r[1][:mode]}"
r = g.configure(10, **{})
puts "#{r[0]} #{r[1].nil?}"
puts Gauge.new(4).option(:color).nil?

class Gauge
  # self calls of the native method, with literal and forwarded keywords
  def tune
    configure(2, tone: 5)[1][:tone]
  end

  def forward(**kw)
    configure(1, **kw)[1].size
  end
end
puts g.tune
puts g.forward(a: 1, b: 2)

# A Ruby class whose initialize takes keywords: `new` is a native name, the lookup finds no native new for it, and the
# builtin new runs its initialize with the keywords (rpg-maker-clone's Scene::Map.new(parent, state, apply_access: false)).
class Route
  def initialize(commands, repeat: false, skippable: true)
    @text = "#{commands.size} #{repeat} #{skippable}"
  end

  def self.from(list)
    new(list, repeat: true)
  end

  def text
    @text
  end
end
puts Route.new([1, 2], skippable: false).text
puts Route.from([1]).text
begin
  Gauge.new(1, 2, x: 3)
rescue ArgumentError => e
  puts "#{e.class}"
end
