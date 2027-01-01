# REOPEN_FIRST_BODY: a class that later code reopens binds its self calls to a method that its opening body defines, also when
# the body ran something before the def (a constant's value). What breaks it stays on the lookup: a method that only a later
# body defines (it does not exist at a call between the bodies), one that a later body defines over the superclass's, and a
# def under a condition in the opening body.
class Shape
  def area = 1
  def late = :base
end
class Box < Shape
  SIDES = [2, 3].map { |v| v + 1 }.freeze
  def put(out, at, v) = out.bytesplice(at, 4, [v].pack("V"))
  def side(i) = SIDES[i]
  def area = side(0) * side(1)
  def fill(out) = put(out, 0, area).bytes
  def ask = late
  def ask_more = more
  def ask_maybe = maybe
  if SIDES.size == 2
    def maybe = :first
  end
end
between = [Box.new.area, Box.new.fill("\0".b * 4), Box.new.ask, (Box.new.ask_more rescue :none), Box.new.ask_maybe]
class Box
  LATER = SIDES.sum
  def late = :box
  def more = LATER
  def maybe = :second
end
class Crate < Box
  def side(i) = 10 + i
end
after = [Box.new.area, Box.new.ask, Box.new.ask_more, Box.new.ask_maybe, Crate.new.area, Crate.new.fill("\0".b * 4)]
[between, after]
