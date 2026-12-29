# CONST_ROM (const_rom_strings_kept, core_methods_changed): alias_method in class String gives a builtin name to a method that changes self.
# No constant is a static object in such a program: the write below went into read-only memory before.
class Tbl
  K = ["ab", "cd", "ef"].freeze
  H = { x: "hx", y: "hy" }.freeze
end
class String
  def bang
    self << "!"
  end
  alias_method :upcase, :bang
end
x = Tbl::K[0].upcase
[x, Tbl::K, Tbl::H]
