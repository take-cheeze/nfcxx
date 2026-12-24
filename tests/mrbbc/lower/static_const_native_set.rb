# A constant that --closed-native names and the program assigns: a read is the program's value, not the core class of the start.
class Mine
  def self.name2 = :mine
end
Before = "x".is_a?(String)
Integer = Mine
def reads = [Integer, ::Integer.name2, "a".is_a?(String), Integer.name2]
[Before, reads, 3.is_a?(Integer), Symbol]
