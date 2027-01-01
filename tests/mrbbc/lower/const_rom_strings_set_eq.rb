# CONST_ROM (const_rom_strings_kept) and SET_SMALL: Array#- and Array#& ask an instance of a program class == of the other
# Array's elements, so a constant's Strings reach the program's == (a comparison method, which the rule counts as a
# reader that may change them). No constant here is a static object: the writes below show.
class Tbl
  K = ["ab", "cd"].freeze
  L = ["ef", "gh"].freeze
  KEPT = ["ij", "kl"].freeze
end
class Probe
  def ==(other)
    other << "!" if other.is_a?(String)
    false
  end
end
a = [Probe.new] - Tbl::K
b = [Probe.new] & Tbl::L
c = (%w[ij zz] - Tbl::KEPT).size + [Probe.new].size
[a.size, b.size, c, Tbl::K, Tbl::L, Tbl::KEPT]
