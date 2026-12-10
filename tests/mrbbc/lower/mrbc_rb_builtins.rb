# The builtins the native mrbc_rb (docs/notes/mrbc-rb-native.md) needed, with the values CRuby gives (the .want: the pinned
# mruby has no Array#pop(n), Encoding or /.../n): pop(n) (the counted pop form, once refused: err/array_pop_count), any?,
# none? and all? of a pattern, Integer#div, blockless times and each_byte consumed by a block method, each_char.with_index
# with a block method, sum with a block, byteslice of a Range, a compare_by_identity Hash's String key (kept, not copied),
# a /.../n Regexp, index of a Regexp, File.join beside a program's own join, Encoding.find, and the encoding of join and <<.
class Loc
  def join(other) = "joined #{other}"
end

a = [1, 2, 3, 4]
popped = [a.pop(2), a]
pat = [[1, 2].any?(Integer), [1, 2].none?(String), [1, "x"].all?(Integer), [:a, :b].any?(:b)]
divs = [7.div(2), -7.div(2), 7.5.div(2)]
times = [3.times.map { |i| i * 10 }, "ab".each_byte.map { |b| b + 1 }, 4.times.select(&:even?)]
chars = ["abc".each_char.with_index.map { |c, i| "#{c}#{i}" }, "abc".each_char.with_index.sum { |_c, i| i }]
sums = [[1, 2, 3].sum { |x| x * 2 }, [].sum { |x| x }]
bytes = ["hello".byteslice(1..3), "hello".byteslice(2..), "hello".byteslice(9..), "hello".byteslice(-3..-2)]
k = "a"
h = {}.compare_by_identity
h[k] = 1
ident = [h[k], h["a"], h.keys[0].equal?(k)]
bin = "# frozen\n  x = 1\n".b
rx = [bin.match?(/\A#/n), bin.index(/^ +x/n), "abcabc".index(/c/, 3), "abc".index(/z/), (/ab/n).source]
paths = [File.join("a", "b"), Loc.new.join(1)]
encs = [Encoding.find("utf-8").to_s, Encoding.find("ASCII-8BIT").to_s, Encoding.find("binary").to_s]
s = "".b
s << "é"
joined = [["x".b, "\xff".b].join.encoding.to_s, ["\xff".b, "x"].join.encoding.to_s, ["é", "x".b].join.encoding.to_s, s.encoding.to_s]
[popped, pat, divs, times, chars, sums, bytes, ident, rx, paths, encs, joined]
