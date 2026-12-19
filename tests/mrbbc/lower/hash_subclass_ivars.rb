class Opts < Hash
  def initialize(parent = nil)
    @parent = parent
    if @parent.is_a?(Opts)
      super() { |h, k| @parent[k] }
    else
      super()
      update(@parent) if @parent
    end
  end

  def parent
    @parent
  end

  def own
    keys.sort
  end
end

class Bag < Array
  def tag
    @tag
  end

  def initialize(tag)
    @tag = tag
    super()
  end
end

base = Opts.new({ a: 1 })
child = Opts.new(base)
child[:b] = 2
r = [base.parent.to_a, base.own, child.parent.equal?(base), child[:a], child[:b], child.own, child.instance_variables]
d = child.dup
r << d.parent.equal?(base) << d.class.to_s << d.instance_variable_get(:@parent).class.to_s
m = base.merge(c: 3)
r << m.class.to_s << m.parent.to_a << m.own
b = Bag.new(:t)
b << 1 << 2
r << b.tag << b.size << b.instance_variable_get(:@tag) << b.instance_variables << b.dup.tag << b.class.to_s
r << (Opts.new.parent.nil?) << Opts.new.instance_variables
r
