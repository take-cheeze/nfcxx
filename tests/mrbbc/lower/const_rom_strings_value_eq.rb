# CONST_ROM (const_rom_strings_kept): Hash#value? and has_value? ask the argument `==` with each value of the Hash, so an
# object of the program given to them gets the constant's Strings as arguments (Probe#== changes them): H and G are the
# heap's, and KEPT, which no value? asks, is a static object.
class Tbl
  H = { x: "hx", y: "hy" }.freeze
  G = { x: "gx" }.freeze
  KEPT = { x: "kx", y: "ky" }.freeze
end
class Probe
  def ==(other)
    other << "!" unless other.frozen?
    false
  end
end
a = Tbl::H.value?(Probe.new)
b = Tbl::G.has_value?(Probe.new)
c = Tbl::KEPT[:y]
d = Tbl::KEPT.size
[a, b, c, d, Tbl::H, Tbl::G, Tbl::KEPT]
