class Lines
  def each_line = yield("mine")
end

out = []
word = "あいうabc"
at = [0, 3]
at.each { |i| out << word.slice(i) << word.slice(i, 2) }
out << word.slice(-1) << word.slice(6) << word.slice(6, 1) << word.slice(2, 10)
[Lines.new, "一\n二\n"].each { |s| s.each_line { |l| out << l.chomp } }
out
