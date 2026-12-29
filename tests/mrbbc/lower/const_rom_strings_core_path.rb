# CONST_ROM (const_rom_strings_kept, core_methods_changed): String is reopened through a path (class Object::String).
# No constant is a static object in such a program: the write below went into read-only memory before.
class Tbl
  K = ["ab", "cd", "ef"].freeze
  H = { x: "hx", y: "hy" }.freeze
end
class Object::String
  def upcase
    self << "!"
  end
end
x = Tbl::K[0].upcase
[x, Tbl::K, Tbl::H]
