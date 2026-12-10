# Exception#message as a self call in a program's exception class: the message given to super, a default message, and a
# method that copies the exception with the message it carries
class Fault < ArgumentError
  def initialize(names, msg = nil)
    @names = names
    super(msg || "bad #{names.join(',')}")
  end

  attr_reader :names

  def renamed(&blk) = self.class.new(names.map(&blk), message)
  def shout = message.upcase
end

class Plain < StandardError
  def describe = "#{self.class}: #{message}"
end

def all
  f = Fault.new(%w[a b])
  g = f.renamed { |n| n.upcase }
  out = [f.message, g.message, g.names.join(','), f.shout]
  out << Fault.new(['x'], 'custom').renamed { |n| n + '!' }.message
  out << Plain.new.describe << Plain.new('why').describe
  begin
    raise Fault.new(['z'])
  rescue ArgumentError => e
    out << e.renamed { |n| n * 2 }.message
  end
  out
end

all
