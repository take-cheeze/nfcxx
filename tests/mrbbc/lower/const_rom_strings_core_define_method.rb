# CONST_ROM (const_rom_strings_kept, core_methods_changed): String.define_method replaces a builtin.
# No constant is a static object in such a program: the write below went into read-only memory before.
class Tbl
  K = ["ab", "cd", "ef"].freeze
  H = { x: "hx", y: "hy" }.freeze
end
String.define_method(:upcase) { self << "!" }
x = Tbl::K[0].upcase
[x, Tbl::K, Tbl::H]
