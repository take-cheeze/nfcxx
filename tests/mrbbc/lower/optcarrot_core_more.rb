# Core methods optcarrot's native route needs: Integer#[] (its header bits), a splat of a Range in an Array literal
# (`[*0..4096]`), Hash#compare_by_identity (its LUT keyed by bank arrays), String#sum (the video checksum), and
# Integer#step without a block (its I/O mappings) and with one while the program defines a step of its own (NES#step)
class Nes
  def initialize
    @frames = 0
  end

  def step
    @frames += 1
  end

  def run(n)
    n.times { step }
    total = 0
    1.step(9, 4) { |i| total += i }
    [@frames, total, 0x2000.step(0x2010, 8).to_a, 10.step(4, -3).map { |x| x * 2 }, 3.step(5).to_a]
  end
end
bits = [0b1010[0], 0b1010[1], 0b1010[3], 0b1010[4], -1[70], 5[-1]]
pal = [*0..5]
mixed = [1, *2..4, *0...0, 9]
a = [0, 0]
b = [0, 0]
ident = {}.compare_by_identity
ident[a] = :a
ident[b] = :b
plain = {}
plain[a] = :a
plain[b] = :b
[bits, pal.size, pal.last, mixed, ident.size, ident[a], ident[b], ident[[0, 0]], plain.size, "abc".sum, ("\xff" * 300).sum, [1, 2, 3].sum, Nes.new.run(3)]
