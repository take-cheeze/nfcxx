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
# a table of methods that loses one after the other to a redefinition, with a kept lookup of each of the rest
class LkeRow
  def lkr_a = "a"
  def lkr_b = "b"
  def lkr_c = "c"
  def lkr_d = "d"
  def lkr_e = "e"
  def lkr_f = "f"
end
lke_row = LkeRow.new
lke_rows = lambda { [:lkr_a, :lkr_b, :lkr_c, :lkr_d, :lkr_e, :lkr_f].map { |n| lke_row.respond_to?(n) ? lke_row.public_send(n) : n }.join }
lke_out << lke_rows.call
class LkeRow
  def lkr_b = "B"
end
lke_out << lke_rows.call
class LkeRow
  def lkr_d = "D"
end
lke_out << lke_rows.call
class LkeRow
  def lkr_c = "C"
end
lke_out << lke_rows.call
# a module that gets methods, and modules, after a class has included it
module LkeInner
  def lke_inner = "inner"
end
module LkeOuter; end
class LkeHost
  include LkeOuter
end
lke_host = LkeHost.new
lke_see = lambda { |n| lke_host.respond_to?(n) ? lke_host.public_send(n) : :none }
lke_out << lke_see.call(:lke_inner) << lke_see.call(:lke_outer)
LkeOuter.include(LkeInner)
lke_out << lke_see.call(:lke_inner)
module LkeOuter
  def lke_outer = "outer"
end
lke_out << lke_see.call(:lke_outer)
module LkeFront
  def lke_outer
    "front " + super
  end
end
LkeHost.prepend(LkeFront)
lke_out << lke_see.call(:lke_outer)
module LkeSide
  def lke_side = "side"
end
lke_out << LkeHost.respond_to?(:lke_side) << lke_see.call(:lke_side)
LkeHost.extend(LkeSide)
lke_host.extend(LkeSide)
lke_out << LkeHost.respond_to?(:lke_side) << lke_see.call(:lke_side)
lke_out
