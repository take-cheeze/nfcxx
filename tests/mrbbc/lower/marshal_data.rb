# Marshal.dump and Marshal.load of plain data need no host: the format is CRuby's (4.8), an object met twice is one
# object again, and what a closed program has no table for is refused, not guessed (tests/bc2cpp/mrbbc_uv.rb compares
# the bytes of many more values with CRuby's).
def round(v) = Marshal.load(Marshal.dump(v))
s = "ab"
data = [1, -300, 2**40, nil, true, :sym, 1.5, s, s, ["x", [:sym]]]
back = round(data)
h = round({"k" => [1, 2], sym: 2.5})
refused = begin
  Marshal.dump(Object.new)
rescue NotImplementedError
  :refused
end
short = begin
  Marshal.load("\x04\x08[\x07i\x06")
rescue ArgumentError => e
  e.message
end
flag = data.size > 3
[Marshal.dump([1, :a, "b", nil]).bytes, back == data, back[7].equal?(back[8]), back[7].equal?(s), h["k"], h[:sym], refused, short,
 Marshal.load(Marshal.dump([flag && 7, flag ? :yes : :no]))]
