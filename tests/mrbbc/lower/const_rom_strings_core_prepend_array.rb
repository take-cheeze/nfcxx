# CONST_ROM (const_rom_strings_kept, core_methods_changed): a module prepended to Array overrides size.
# No constant is a static object in such a program: the write below went into read-only memory before.
class Tbl
  K = ["ab", "cd", "ef"].freeze
  H = { x: "hx", y: "hy" }.freeze
end
module Poke
  def size
    self[0] << "!"
    1
  end
end
Array.prepend Poke
x = Tbl::K.size
[x, Tbl::K, Tbl::H]
