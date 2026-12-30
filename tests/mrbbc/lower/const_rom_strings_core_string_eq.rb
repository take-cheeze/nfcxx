# CONST_ROM (const_rom_strings_kept, core_methods_changed) and STR_OWN_OP: the program's String#== changes its receiver, and
# Array#include?, #index and Hash#key call it on the constant's Strings (as the pinned mruby does). No constant is a static
# object in such a program.
class Tbl
  K = ["ab", "cd", "ef"].freeze
  H = { x: "hx", y: "hy" }.freeze
end
class String
  def ==(other)
    self << "!" unless frozen?
    equal?(other)
  end
end
a = Tbl::K.include?("zz")
b = Tbl::K.index("zz")
c = Tbl::H.key("zz")
[a, b, c, Tbl::K, Tbl::H]
