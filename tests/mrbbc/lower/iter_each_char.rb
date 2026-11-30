def digits?(s)
  return false if s.empty?
  s.each_char { |c| return false unless c >= "0" && c <= "9" }
  true
end
class CharSource
  def each_char
    yield "custom"
    :own_return
  end
end
text = "a\0\xff日本語".b.freeze
items = []
identity = text.each_char { |char| items << char }
copy = items[0]
copy << "!"
empty = "".freeze
empty_result = empty.each_char { items << "wrong" }
changed = "ab"
seen = []
changed.each_char do |char|
  seen << char
  changed << "c" if seen.length == 1
end
shrunk = "abc"
short = []
shrunk.each_char do |char|
  short << char
  shrunk.chop!
  shrunk.chop!
  shrunk.chop!
end
broken = "abc".each_char { |char| break [char, :break] }
skipped = []
"abc".each_char { |char| next if char == "b"; skipped << char }
custom = []
own = CharSource.new.each_char { |char| custom << char }
[items, identity.equal?(text), text, empty_result.equal?(empty), seen, short, broken, skipped, ["", "0", "00123", "1a", "-1", "12\0", "日本語".b].map { |s| digits?(s) }, custom, own]
