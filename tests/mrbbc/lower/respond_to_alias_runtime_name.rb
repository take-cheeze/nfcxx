# An alias of respond_to? tests a name the program builds at run time (the names below are def-only: no literal spells them).
class RtaK
  alias can? respond_to?
  def rta_one; 1; end
  def rta_two; 2; end
  def rta_end; 0; end
  private
  def rta_hid; 3; end
  def rta_hend; 0; end
end
pre = %w[rta_].first
o = RtaK.new
[o.can?(pre + "one"), o.can?((pre + "two").to_sym), o.can?(pre + "nope"), o.can?(pre + "hid")]
