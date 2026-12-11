# A Float literal's box is kept in its site's cell for the next runs (mrbbc_flt_lit). Under GC stress a collection between
# the runs must not free that box: the walking pool's sweep visits the cells, and the third block run of this map read a
# freed (then reused) 12.92 when the literal's cell had no stack bit.
red, green, blue = [0, 0, 0].map do |c|
  v = c / 255.0
  v / 12.92
end
[red, green, blue, 0.2126 * red + 0.7152 * green + 0.0722 * blue]
