# CONST_ROM (const_rom_strings_kept, core_methods_changed): a block of String.class_eval defines a method of a builtin name.
# No constant is a static object in such a program: the write below went into read-only memory before.
class Tbl
  K = ["ab", "cd", "ef"].freeze
  H = { x: "hx", y: "hy" }.freeze
end
String.class_eval do
  def upcase
    self << "!"
  end
end
x = Tbl::K[0].upcase
[x, Tbl::K, Tbl::H]
