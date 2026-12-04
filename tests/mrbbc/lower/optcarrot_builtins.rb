# The core builtins optcarrot's ROM loading, PPU and option parsing use: String#slice! and Array#slice!, Array#rotate and
# rotate!, unshift and prepend (a splat too), tr and tr_s (ranges and ^), zip (with and without a block), transpose, and
# unpack of a header template.
out = []
s = "abcdefgh"
out << [s.slice!(0, 3), s]
out << [s.slice!(1), s]
out << [s.slice!(-2, 5), s]
out << [s.slice!(9, 1), s.slice!(3, 1), s]
t = "0123456789"
out << [t.slice!(2..4), t, t.slice!(-3..), t, t.slice!(1...1), t]
bin = "NES\x1a\x02\x01\x00\x00rest"
hdr = bin.slice!(0, 8)
h4 = hdr.unpack("a4C4")
out << [h4[0] == "NES\x1a", h4[1, 4], bin, hdr.unpack("a3CvV")[1, 3]]
out << ["PK\x03\x04\x14\x00\x00\x00\x08\x00abcd".unpack("a4v5")[1, 5], "\x01\x02\x03\x04\x05".unpack("NnC")]
a = (0..9).to_a
out << [a.slice!(0, 3), a]
out << [a.slice!(1), a, a.slice!(10), a.slice!(-1)]
out << [a.slice!(1..2), a, a.slice!(7, 2), a.slice!(4, 0), a]
buf = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18]
banks = (0...2).map { buf.slice!(0, 8) }
out << [banks, buf]
r = [1, 2, 3, 4, 5]
out << [r.rotate, r.rotate(2), r.rotate(-1), r.rotate(12), r]
same = r.rotate!(2)
out << [same.equal?(r), r, r.rotate!(-3), r.rotate!, r.rotate!(0), [].rotate!(3), [].rotate(1)]
px = (0...16).to_a
4.times { px.rotate!(8) }
out << [px]
u = [3, 4]
out << [u.unshift(1, 2), u.unshift, u.prepend(0), u]
args = %w[-a -b]
argv = ["x"]
argv.unshift(*args)
out << [argv, argv.unshift(*argv)]
out << ["hello".tr("el", "ip"), "hello".tr("a-y", "b-z"), "hello".tr("^l", "*"), "hello".tr("lo", ""), "a_b_c".tr("_", "-")]
out << ["hello".tr_s("l", "r"), "aabbcc".tr_s("ab", "x"), "hello".tr("a-z", "A-Z"), "line1\nline2\n".tr("\n", ";")]
w = "hello"
out << [w.tr!("l", "L"), w, w.tr!("z", "y"), "aaa".tr_s!("a", "b")]
out << [[1, 2, 3].zip([4, 5, 6], [7, 8]), [1, 2].zip, [].zip([1])]
pairs = []
res = %w[a b c].zip(%w[1 2 3]) { |param, arg| pairs << param + "=" + arg }
out << [res, pairs]
out << [[[1, 2], [3, 4], [5, 6]].transpose, [].transpose, [[1, 2, 3]].transpose]
grid = (0..2).map { |j| (0...4).map { |i| i * 10 + j } }.transpose
out << [grid]
out << [File.extname("a/b.nes"), File.extname("rom.zip"), File.extname("noext"), File.extname(".bashrc"), File.extname("a.b.c")]
out << [File.extname("dir.d/file"), File.extname("x.rb/"), File.basename("a/b/c.nes"), File.basename("/"), File.basename("c/")]
out << [File.extname("rom.NES").downcase == ".nes"]
out
