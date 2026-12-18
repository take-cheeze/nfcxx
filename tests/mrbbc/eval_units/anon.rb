# anonymous classes: the key is the order they were made in
k = Class.new
k.class_eval "def hi = :hi"
j = Class.new(k)
j.class_eval "def hi2 = hi.to_s * 2"
j.class_eval("def self.tag = :j")
puts k.new.hi, j.new.hi2
Named = Class.new do
  class_eval "def named = :named"
end
puts Named.new.named
