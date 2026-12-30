# CONST_ROM (const_rom_strings_kept) and SPLAT_COUNTS: a builtin called with a splat gives the constant's Strings out as any
# other call of it does (`K.first(*n)`), so a constant whose String is changed through one is not a static object.
class Tbl
  K = ["ab", "cd", "ef"].freeze
  L = ["gh", "ij"].freeze
  KEPT = ["kl", "mn"].freeze
end
n = [2]
none = []
Tbl::K.first(*n)[1] << "!"
Tbl::L.last(*none) << "?"
x = Tbl::KEPT.first(*n).size + Tbl::KEPT.include?(*["mn"]).to_s.size
[x, Tbl::K, Tbl::L, Tbl::KEPT]
