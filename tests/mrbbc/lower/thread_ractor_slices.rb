# Slices of a String while ThreadRactors run (thread_ractor_basic.rb says how these run): a String that was sliced before
# they started shares its bytes with a slice a lane takes of it, which writes nothing in it (lanes read a text in pieces so);
# a slice of any other String is a copy. Either way the slices are what one thread gets, and so is a literal that is an
# argument (the "\n" of count). The .want is CRuby 4.0's run with
# Ractor and r.value in ThreadRactor's place.
text = (1..400).map { |i| "line #{i} of the text that the lanes read in pieces\n" }.join
text.byteslice(0, text.bytesize)
shared = ThreadRactor.make_shareable(text)
half = shared.bytesize / 2
plain = ThreadRactor.make_shareable("x" * 1000)
rs = [0, 1, 0, 1].map do |k|
  ThreadRactor.new do
    piece = shared.byteslice(k * half, half)
    inner = piece.byteslice(200, 300)
    [piece.bytesize, piece.count("\n"), inner.count("e"), inner.bytesize, plain.byteslice(10, 500).bytesize]
  end
end
mine = shared.byteslice(100, 500)
other = plain.byteslice(1, 600)
got = rs.map { |r| r.value }
# (a literal that is an argument, met first in a lane: its site's cell is not the lane's to fill, and the same site answers
# here after a collection)
junk = (1..3000).map { |i| [i.to_s] }.size
GC.start
[got, mine.bytesize, mine.count("\n"), other.bytesize, shared.byteslice(0, 13), mine.byteslice(0, 7),
 [0, 1].map { |k| shared.byteslice(k * half, half).count("\n") }, junk]
