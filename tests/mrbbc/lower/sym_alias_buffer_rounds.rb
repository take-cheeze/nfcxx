# SYM_ALIAS: a static symbol is kept by the address its name came at, and a hit compares the bytes, because a buffer comes
# again with another name. Names built at run time (the same short-lived String buffers, round after round) read and write
# instance variables, answer respond_to? and are sent, each under several names of the same length and of other lengths.
class SaBox
  def initialize
    @aa = 1
    @ab = 2
    @ba = 3
    @long_name = 4
  end
  def aa = 10
  def ab = 20
  def ba = 30
  def long_name = 40
end
box = SaBox.new
out = []
names = %w[aa ab ba long_name aa ba ab zz]
5.times do |round|
  names.each_with_index do |n, i|
    key = "@" + n
    out << box.instance_variable_get(key)
    out << box.instance_variable_defined?(key)
    out << box.respond_to?(n.dup)
    out << (box.respond_to?(n) ? box.public_send(n.dup) : nil)
    box.instance_variable_set("@" + names[(i + round) % 4], round * 100 + i)
    out << n.to_sym.inspect << ("@" + n).to_sym.size
  end
end
out.inspect
