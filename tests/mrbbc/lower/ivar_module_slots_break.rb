# The receivers of a module's methods are all the classes that include it. Named#label reads @tag, which only A and B set
# (in their own initialize): D includes Named and never sets @tag, so D's layout lacks the name and that read keeps the
# name lookup. @name is set by every receiver (and by the module's own set_name), so its sites still get a slot hint, and
# D's receiver checks it at run time. The values are as in ivar_module_slots.rb's.
module Named
  attr_accessor :name

  def label
    "#{@tag}/#{@name}"
  end

  def set_name(v)
    @name = v
    self
  end
end

class A
  include Named

  def initialize
    @tag = :ta
    @name = :a
  end
end

class B
  include Named

  def initialize
    @x = 1
    @tag = :tb
    @name = :b
  end
end

class D
  include Named

  def initialize
    @d = 4
  end
end

objs = [A.new, B.new, D.new]
out = objs.map { |o| o.label }
objs[0].set_name(:z)
objs[1].name = :bb
objs[2].name = :dd
out << objs[0].name << objs[1].label << objs[2].label
out << objs.map { |o| o.instance_variables }
out
