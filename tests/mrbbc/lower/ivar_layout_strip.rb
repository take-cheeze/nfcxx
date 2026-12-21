# --strip-symtab: a class's ivar layout takes the addresses of its names' strings, and those names are not pre-created
# when numbering (ivar_layout_table skips @-names under --strip-symtab), so the layout's global must resolve them first.
class StripPt
  def initialize
    @a = 1
    @b = 2
    @c = 3
  end

  def all = [@a, @b, @c]
  def set_b(v) = (@b = v; self)
end

[StripPt.new.all, StripPt.new.set_b(9).all]
