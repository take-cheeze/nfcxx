# CONST_ROM (const_rom_strings_kept, core_methods_changed): a block of Array.module_eval defines a method of a builtin name.
# No constant is a static object in such a program: the write below went into read-only memory before.
class Tbl
  K = ["ab", "cd", "ef"].freeze
  H = { x: "hx", y: "hy" }.freeze
end
Array.module_eval do
  def size
    self[0] << "!"
    1
  end
end
x = Tbl::K.size
[x, Tbl::K, Tbl::H]
