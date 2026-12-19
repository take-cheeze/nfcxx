# A module's instance methods and attribute accessors have no class layout of their own: their instance variables get a
# slot hint (--ivar-slot-hints: mrbbc_getiv_s, mrbbc_setiv_s) when every class that can receive them has the name in its
# layout. Here A, B and C (a subclass of A) all set @name, at other slots in B and C, so each receiver checks its own slot
# at run time and the hint stays right in value. ivar_module_slots.flags turns the hints on.
module Named
  attr_accessor :name

  def label
    "#{@name}!"
  end

  def set_name(v)
    @name = v
    self
  end
end

class A
  include Named

  def initialize
    @name = :a
  end
end

class B
  include Named

  def initialize
    @x = 1
    @name = :b
  end
end

class C < A
  def initialize
    @extra = 2
    super
  end
end

objs = [A.new, B.new, C.new]
out = objs.map { |o| o.label }
objs[0].set_name(:z)
objs[1].name = :bb
out << objs[0].name << objs[1].label << objs[2].name << objs[2].set_name(:cc).label
out << objs.map { |o| o.instance_variables }
out
