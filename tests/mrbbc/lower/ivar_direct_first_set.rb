# IVAR_DIRECT first-set inline fast path: in-order first sets in initialize write directly to slot[j] and bump o->hi without
# calling mrbbc_setiv_ic, while out-of-order first sets, removed ivars, frozen objects, and objects with overflow/extend fall
# back to mrbbc_setiv_ic and preserve Ruby instance_variables order and FrozenError semantics.
class Widget
  def initialize(a, b, c = nil)
    @a = a
    @b = b
    @c = c unless c.nil?
  end

  def set_out_of_order
    @c = 30
    @a = 10
    @b = 20
    self
  end

  def set_c(v)
    @c = v
  end

  def drop_a
    remove_instance_variable(:@a)
  end

  def reset_a(v)
    @a = v
  end

  def state
    [instance_variables, @a, @b, @c]
  end
end

class SubWidget < Widget
  def initialize(a, b, d)
    super(a, b)
    @d = d
  end

  def sub_state
    [instance_variables, @a, @b, @c, @d]
  end
end

module Extra
  def tag = :extra
end

w1 = Widget.new(1, 2)
w2 = Widget.new(3, 4, 5)
p w1.state
p w2.state
w1.set_c(9)
p w1.state

# Out-of-order first set on freshly allocated object must preserve insertion order
w3 = Widget.allocate.set_out_of_order
p w3.state

# Removing an earlier ivar and re-setting it must append it to the end of instance_variables
w2.drop_a
w2.reset_a(99)
p w2.state

# Extended object (o->iv != NULL) falls back safely
w4 = Widget.allocate
w4.extend(Extra)
w4.set_c(7)
p [w4.tag, w4.state]

# Subclass inheriting layout prefix
s = SubWidget.new(1, 2, 3)
p s.sub_state

# Frozen object raises FrozenError on first set
wf = Widget.new(1, 2).freeze
p (begin; wf.set_c(4); rescue FrozenError; :frozen; end)
p wf.state
0
