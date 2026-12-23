# A class with its own === is asked: the program defines the name, so every === is looked up before the builtin's.
class One
  def self.===(x) = x == 1
end
class Wrap < Array
  def self.===(x) = x == :wrapped
end
def kind(x)
  case x
  when One then :one
  when Wrap then :wrap
  when Array then :array
  when String then :string
  else :other
  end
end
[1, 2, :wrapped, Wrap.new, [1], "s", nil].map { |v| kind(v) }
