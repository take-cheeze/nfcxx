# CONST_ROM (const_rom_strings_kept, core_methods_changed): String is reopened under another name (S = String; class S).
# No constant is a static object in such a program: the write below went into read-only memory before.
class Tbl
  K = ["ab", "cd", "ef"].freeze
  H = { x: "hx", y: "hy" }.freeze
end
S = String
class S
  def upcase
    self << "!"
  end
end
x = Tbl::K[0].upcase
[x, Tbl::K, Tbl::H]
