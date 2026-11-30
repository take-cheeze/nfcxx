def hash_iteration_return(hash)
  hash.each { |key, value| return "returned" }
end
hash = { a: 1, b: 2 }
pairs = []
returned = hash.each { |pair| pairs << pair; "allocated".dup }
fields = []
hash.each { |key, value| fields << [key, value] }
memo = []
with_object = hash.each_with_object(memo) { |pair, object| object << pair; "allocated".dup }
stopped = hash.each { |pair| break "stopped" }
left = hash_iteration_return(hash)
hash[:after] = 3
frozen_rows = []
{ a: 1 }.freeze.each { |key, value| frozen_rows << [key, value] }
frozen_key = "frozen".freeze
key_identity = []
{ frozen_key => 1 }.each { |key, value| key_identity << [key.equal?(frozen_key), key.frozen?] }
mutable_key = "name"
key_hash = { mutable_key => 1 }
mutable_key.setbyte(0, 88)
key_snapshot = []
key_hash.each { |key, value| key_snapshot << [key, key.frozen?, key.equal?(mutable_key)] }
$hash_nested = []
$hash_iteration_source = { a: 1, b: 2 }
$hash_iteration_source.each do |outer|
  $hash_iteration_source.each { |inner| $hash_nested << [outer[0], inner[0]] }
end
result = [pairs, fields, returned.equal?(hash), memo, with_object.equal?(memo), stopped, left, hash[:after], frozen_rows, key_identity, key_snapshot, $hash_nested, {}.each { 1 }.size, {}.each_with_object(false) { 1 }, { a: 1 }.each_with_object(nil) { |pair, object| pair }, hash.each(&:first).equal?(hash)]
result
