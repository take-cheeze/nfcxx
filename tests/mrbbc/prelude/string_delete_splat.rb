# String#delete, delete! and count with a splat, beside a class with a delete of its own
class Q
  def delete(*a, &b) = [:q, a]
  def self.delete(*a) = [:s, a]
end
s = +"hello"
s.delete!("l")
sets = ["e", "e"]
p s, s.delete(*sets), Q.new.delete(*sets), "a-c".delete("a-b"), "hello".count(*["l"])
p "hello world".delete("a-z", "^l"), "hello world".count("lo", "o")
