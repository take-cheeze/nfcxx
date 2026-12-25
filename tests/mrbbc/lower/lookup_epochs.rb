# What the lookup caches must see: a method defined, redefined, removed or included after a call has looked its name up, a name
# that starts as another one does, and the subclasses made between two questions.
class LkeBase
  def lke_name = "base"
  def lke_names = "names"
end
class LkeSub < LkeBase; end
module LkeMod
  def lke_name = "mod"
  def lke_extra = "extra"
end
lke_o = LkeSub.new
lke_ask = lambda { |n| lke_o.respond_to?(n) ? lke_o.public_send(n) : :none }
lke_out = [lke_ask.call(:lke_name), lke_ask.call(:lke_names), lke_ask.call(:lke_extra), lke_ask.call(:lke_late)]
class LkeSub
  def lke_late = "late"
end
lke_out << lke_ask.call(:lke_late) << lke_ask.call(:lke_name)
LkeSub.include(LkeMod)
lke_out << lke_ask.call(:lke_name) << lke_ask.call(:lke_extra)
class LkeSub
  def lke_name = "sub"
end
lke_out << lke_ask.call(:lke_name) << lke_ask.call(:lke_names)
class LkeSub
  remove_method :lke_name
end
lke_out << lke_ask.call(:lke_name)
def lke_o.lke_name = "own"
lke_out << lke_ask.call(:lke_name)
class LkeBase
  def self.lke_make = "make"
end
lke_out << LkeSub.lke_make
class LkeSub
  def self.lke_make = "sub make"
end
lke_out << LkeSub.lke_make << LkeBase.lke_make
lke_out << LkeBase.subclasses.map { |c| c.name }
class LkeTwo < LkeBase; end
class LkeThree < LkeTwo; end
lke_out << LkeBase.subclasses.map { |c| c.name } << LkeTwo.subclasses.map { |c| c.name } << LkeThree.subclasses << LkeSub.subclasses
lke_made = Class.new(LkeThree)
lke_out << (LkeThree.subclasses == [lke_made])
lke_out
