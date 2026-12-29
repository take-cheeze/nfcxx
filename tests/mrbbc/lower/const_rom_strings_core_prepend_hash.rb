# CONST_ROM (const_rom_strings_kept, core_methods_changed): a module prepended to Hash overrides size.
# No constant is a static object in such a program: the write below went into read-only memory before.
class Tbl
  K = ["ab", "cd", "ef"].freeze
  H = { x: "hx", y: "hy" }.freeze
end
module Poke
  def size
    self[:x] << "!"
    1
  end
end
Hash.prepend Poke
x = Tbl::H.size
[x, Tbl::K, Tbl::H]
