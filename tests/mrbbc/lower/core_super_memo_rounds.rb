# CORE_SUPER_MEMO (super_lookup): a super that ended at the core class's builtin is kept by class, owner, name and argument
# count for one method epoch. Each round calls the same supers again, then the program puts a method between the class and
# the core class (a module included, a superclass reopened), which the next round's super must reach.
class CsmBase < Hash
end
class CsmHash < CsmBase
  def [](key)
    super(key.to_s)
  end
  def fetch(key, *rest)
    super(key.to_s, *rest)
  end
  def size
    super + 100
  end
end
class CsmOther < Hash
  def [](key)
    super(key.to_s.upcase)
  end
end
class CsmAry < Array
  def first(*n)
    r = super
    n.empty? ? [r] : r
  end
end
class CsmStr < String
  def upcase
    "<" + super + ">"
  end
end
module CsmTap
  def [](key)
    "tap:" + super.to_s
  end
end
def csm_round(out, h, o, a, s)
  3.times do
    out << h[:a] << h.fetch(:b) << h.fetch(:zz, "dflt") << h.size
    out << o[:a] << a.first << a.first(2) << s.upcase
  end
end
h = CsmHash.new
h["a"] = 1
h["b"] = 2
o = CsmOther.new
o["A"] = 9
a = CsmAry.new
a << 4 << 5 << 6
s = CsmStr.new("xy")
out = []
csm_round(out, h, o, a, s)
class CsmBase
  def [](key)
    "base:" + super.to_s
  end
  def size
    super * 2
  end
end
csm_round(out, h, o, a, s)
class CsmHash
  include CsmTap
end
csm_round(out, h, o, a, s)
out.inspect
