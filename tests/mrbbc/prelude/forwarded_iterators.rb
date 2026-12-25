# define_method of a core iterator's name (each_line) that sends it on by name, beside a String's own each_line.with_index
class Fwd
  def self.forwarder(name) = proc { |*a, &b| @o.__send__(name, *a, &b) }
  def initialize(o) = @o = o
  %w[each_line each_char size].each { |name| define_method(name, forwarder(name.to_sym)) }
end
def go(s)
  s.each_line { |l| p l }

  s.each_line("b") { |l| p l }
  s.each_line.with_index { |l, i| p [l, i] } if String === s
  s.each_char { |l| p l }
  p s.size
end
go("a\nb\n")
go(Fwd.new("a\nb\n"))
class Fwd2
  def self.forwarder(name) = proc { |*a, &b| @o.__send__(name, *a, &b) }.ruby2_keywords
  def initialize(o) = @o = o
  %w[each_line each_char size].each { |name| define_method(name, forwarder(name.to_sym)) }
end
Fwd2.new("a\nb\n").each_line(chomp: true) { |l| p l }
p Fwd2.new("a\nb\n").each_line.to_a
