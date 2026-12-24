# The json library of a compiled program (json_prelude.rb, nfcpoly's parser) against CRuby's.
require "json"

def error(label)
  yield
  puts "#{label}: no error"
rescue JSON::JSONError, TypeError => e
  puts "#{label}: #{e.class} #{e.is_a?(StandardError)}"
end

class Point
  def initialize(x, y)
    @x = x
    @y = y
  end

  def to_json(*args) = { "x" => @x, "y" => @y }.to_json(*args)
end

class Plain
  def to_s = "plain \"object\""
end

text = <<'JSON'
  {"a": [1, -2, 3.5, 1e3, true, false, null], "nested": {"k": {"deep": []}}, "empty": {},
   "s": "quote \" slash \/ tab \t nl \n u \u00e9 \ud83d\ude00 日本", "a": "last wins",
   "big": 123456789012345678901234567890, "neg": -9223372036854775808, "max": 9223372036854775807, "over": 9223372036854775808}
JSON
value = JSON.parse(text)
p value.keys, value["a"], value["nested"] == { "k" => { "deep" => [] } }, value["big"], value["neg"], value["max"], value["over"]
puts value["s"], JSON.parse('"back \\\\ slash"')
p value["s"].encoding == Encoding::UTF_8
p JSON.parse(text, symbolize_names: true)[:nested] == { k: { deep: [] } }
p JSON.parse("2"), JSON.parse(" \"x\" "), JSON.parse("null"), JSON.parse("[1.5e300, 0.1, -0.0]")
puts JSON.generate(value)
# (an empty container, and a Float with an exponent, are written differently by json 2.7 and 2.10)
puts JSON.pretty_generate(value.reject { |k, _| ["nested", "empty"].include?(k) })
p ["[]", "[\n\n]"].include?(JSON.pretty_generate([])), ["{}", "{\n}"].include?(JSON.pretty_generate({}))
puts JSON.pretty_generate([[3], { "a" => {"b" => nil} }, [1, [2]]])
puts JSON.generate([1, 2.0, -0.5, 100.0, nil, true, :sym, "é\u0001\u007f/"])
puts JSON.generate({ 1 => 2, nil => 3, sym: :value, 1.5 => [] })
puts JSON.generate([Point.new(1, "two"), Plain.new]), JSON.pretty_generate({ "p" => Point.new(1, [2]) })
puts [1, "a", nil].to_json, "str".to_json, nil.to_json, 1.to_json, { a: 1 }.to_json, Point.new(3, 4).to_json, :s.to_json
puts JSON.dump({ "x" => [1] }), JSON.generate("x"), JSON.generate([1, { "a" => 2 }], space: " ", array_nl: "\n")
["", "[1,]", "{\"a\" 1}", "[1", "nul", "{\"a\":1,}", "[1] x", "\"\n\"", "[01]", "[1.]"].each { |bad| error(bad.inspect) { JSON.parse(bad) } }
error("nil") { JSON.parse(nil) }
error("NaN") { JSON.generate([0.0 / 0.0]) }
# json 2.18 (Ruby 4.0) lets 101 pass, json 2.7 does not
error("deep parse") { JSON.parse("[" * 102 + "]" * 102) }
p JSON.parse("[" * 100 + "]" * 100).size
error("utf-8") { JSON.generate("\xff") }
deep = []
101.times { deep = [deep] }
error("deep generate") { JSON.generate(deep) }
File.write("lock.json", JSON.pretty_generate({ "nodes" => { "root" => { "inputs" => ["a"] } }, "version" => 7 }) + "\n")
p JSON.parse(File.read("lock.json")) == { "nodes" => { "root" => { "inputs" => ["a"] } }, "version" => 7 }, JSON.load_file("lock.json")["version"]
many = Array.new(200) { |i| { "id" => i, "name" => "n#{i}", "tags" => ["a", i.to_s] } }
p JSON.parse(JSON.generate(many)) == many
