# SPLICE_SAME, ROTATE_HALF: `a[i, n] = b` of n elements inside a plain Array copies them in, and `a.rotate!(k)` of 2k
# elements swaps the halves. What takes the general way: another count, a start before or past the elements, the Array
# itself or no Array as the value, Floats (kept unboxed by the lowered code), a frozen Array, a subclass and other counts.
def tile(px, at, lut)
  px.rotate!(8)
  px[at, 8] = lut
  px
end

px = (0...16).to_a
lut = [10, 11, 12, 13, 14, 15, 16, 17]
p tile(px, 0, lut), tile(px, 8, lut), tile(px, 3, lut)
p (px[2, 3] = [:a, :b, :c]), px
p (px[0, 0] = []), px.size
p (px[14, 2] = [1, 2]), px

# other counts: the Array grows and shrinks
a = [1, 2, 3, 4, 5, 6]
a[1, 2] = [:x]
p a
a[1, 1] = [7, 8, 9]
p a
a[6, 5] = [0, 0]
p a
a[9, 2] = [:far, :off]
p a
a[-2, 2] = [:m, :n]
p a
a[1, 3] = a
p a
a[0, 2] = :one
p a
begin
  a[-40, 2] = [1, 2]
rescue IndexError => e
  p e.class
end
begin
  a[0, -1] = []
rescue IndexError => e
  p e.class
end

# Floats in both
fl = [1.5, 2.5, 3.5, 4.5]
fl[1, 2] = [9.25, 8.75]
p fl, fl[1] + fl[2]
mix = [1, 2, 3, 4]
mix[0, 2] = [0.5, 1.5]
p mix, mix.sum
fl.rotate!(2)
p fl, fl[0] * 2

# frozen
fr = [1, 2, 3, 4].freeze
[-> { fr[0, 2] = [5, 6] }, -> { fr.rotate!(2) }].each do |f|
  begin
    f.call
  rescue FrozenError => e
    p e.class
  end
end
p fr
src = [5, 6].freeze
ok = [1, 2, 3, 4]
ok[1, 2] = src
p ok

# a subclass of Array
class Pix < Array; end
q = Pix.new
8.times { |i| q << i }
q.rotate!(4)
q[2, 2] = [:s, :t]
p q, q.class

# other rotations
r = [1, 2, 3, 4, 5, 6]
p r.rotate!(3), r.rotate!(2), r.rotate!(-1), r.rotate!(0), r.rotate!(6), r.rotate!(9), r.rotate!
p [].rotate!(0), [1].rotate!(1), [1, 2].rotate!(1), [1, 2, 3].rotate!(1)
same = r.rotate!(3)
p same.equal?(r)
