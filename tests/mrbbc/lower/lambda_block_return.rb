# A return in a block inside a `->` lambda leaves the lambda, not the method (discourse-ai's attached tool functions): nested
# blocks, a yielding method between, recursion, a rescue and an ensure on the way, a lambda in a class body, and a block kept
# past its lambda. The .want is CRuby's.
class Tool
  def wrap
    yield
  end
  def fn
    ->(x) do
      wrap do
        return "nil" if x.nil?
        [1, 2].each { |i| wrap { return "deep #{i}" if x == i } }
        "end"
      end
    end
  end
  def run
    f = fn
    out = [f.call(nil), f.call(1), f.call(2), f.call(3)]
    out << "after"
  end
  def down(n)
    g = ->(k) { [k].each { |v| return v * 10 if v == 0 }; wrap { return down(k - 1).call(k - 1) + 1 } }
    g
  end
  def trail
    log = []
    f = -> do
      begin
        wrap do
          raise "boom"
        end
      rescue RuntimeError => e
        wrap { return e.message }
      ensure
        log << "ensure"
      end
    end
    [f.call, log]
  end
  def kept
    holder = []
    ->() { holder << proc { return 1 } }.call
    holder[0].call
  rescue LocalJumpError => e
    e.message
  end
end
class Body
  F = ->(a) { [a].each { |v| return v + 1 }; 0 }
end
t = Tool.new
result = [t.run, t.down(3).call(3), t.trail, t.kept, Body::F.call(4)]
result
