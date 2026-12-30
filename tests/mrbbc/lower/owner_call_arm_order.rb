# owner_call_arms: three methods of one name, in a class, an unrelated class and a subclass of the first, defined in
# that order. The arm of the subclass must be tested before its superclass's (an instance of the subclass is one of the
# superclass too); "subclass first, else the method's number" is no ordering of these three, so the arms are placed one
# by one, not sorted by it.
class OcaBase
  def who = 1
end
class OcaOther
  def who = 2
end
class OcaSub < OcaBase
  def who = 3
end
class OcaSubSub < OcaSub
end
def oca(x) = x.who
[oca(OcaBase.new), oca(OcaOther.new), oca(OcaSub.new), oca(OcaSubSub.new), oca(OcaOther.new), oca(OcaBase.new)]
