# Self-calls to format, sprintf, method, new, send, p alongside dynamic define_method

class DynHost
  def self.make_dyn(name)
    define_method(name) { :dyn }
  end
  make_dyn(:custom_dyn)

  def self.build(v)
    new(v)
  end

  def initialize(v)
    @v = v
  end

  def run
    m = method(:helper)
    [
      format("%s=%d", "x", @v),
      sprintf("%d", @v + 1),
      m.call,
      send(:helper),
      custom_dyn
    ]
  end

  def helper
    @v * 2
  end
end

DynHost.build(10).run
