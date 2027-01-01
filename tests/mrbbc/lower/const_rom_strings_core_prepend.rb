# CONST_ROM (const_rom_strings_kept, core_methods_changed): a module prepended to String overrides a builtin the rule takes for a reader.
# No constant is a static object in such a program: the write below went into read-only memory before.
class Tbl
  K = ["ab", "cd", "ef"].freeze
  H = { x: "hx", y: "hy" }.freeze
end
module Loud
  def upcase
    self << "!"
    super
  end
end
String.prepend Loud
x = Tbl::K[0].upcase
[x, Tbl::K, Tbl::H]
