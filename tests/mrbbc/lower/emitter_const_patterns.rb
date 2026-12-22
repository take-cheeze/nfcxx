# Constant patterns (`Const[...]`, `Const(...)`, a find and a hash pattern under a constant) and a leading dot after `$2`, as net-imap
# and mail write them. The .want is CRuby's.
Point = Struct.new(:x, :y) do
  def deconstruct = [x, y]
  def deconstruct_keys(_keys) = { x: x, y: y }
end
Tag = Struct.new(:tag, :name) do
  def deconstruct_keys(_keys) = { tag: tag, name: name }
end
def kind(value)
  case value
  in Array[1, *rest] then "arr #{rest}"
  in Point[0, y] then "origin x, y=#{y}"
  in Point(x:, y: 0) then "x axis #{x}"
  in Hash(name: 'a') then "named a"
  in Array[*, :needle, *] then "has needle"
  else "other"
  end
end
def tagged(response)
  response => Tag[tag:, name: status]
  "#{tag}/#{status}"
end
def dotted(text)
  text =~ /(a)(b+)/
  $2
    .upcase
    .reverse
end
result = [[1, 2], [2], Point.new(0, 5), Point.new(3, 0), Point.new(3, 4), { name: "a" }, { name: "b" }, [9, :needle, 1], 7]
          .map { |v| kind(v) } + [tagged(Tag.new("A1", "OK")), dotted("xxabbbz"),
                                   (Point.new(1, 2) in Point[1, _]), (Point.new(1, 2) in Array[1, _])]
result
