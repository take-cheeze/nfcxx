# CONST_ROM (const_rom_strings_kept, core_methods_changed): a module included at the top level gives every value its methods.
# No constant is a static object in such a program.
class Tbl
  K = ["ab", "cd", "ef"].freeze
  H = { x: "hx", y: "hy" }.freeze
end
module Poke
  def poke
    self[0] << "!"
  end
end
include Poke
x = Tbl::K.poke
[x, Tbl::K, Tbl::H]
