# each_line.with_index(offset) { |line, i| } on a String is one loop, and it gives the String back; a class that defines each_line of its own does not change that
class Lines
  def each_line
    yield :own
  end
end
text = "one\ntwo\n\nlast"
out = []
r = text.each_line.with_index(1) { |line, i| out << [i, line.chomp] }
out << r.equal?(text)
text.each_line.with_index { |line, i| out << i if i.odd? }
text.each_line.each_with_index { |line, i| out << line.size + i }
out << text.each_line.with_index(3) { |line, i| break i if line == "\n" }
Lines.new.each_line { |x| out << x }
out
