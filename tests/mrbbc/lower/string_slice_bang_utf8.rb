text = "あいうabcえ"
out = []
out << text.slice!(/./m)
out << text.slice!(0)
out << text.slice!(1, 2)
out << text.slice!(-1)
out << text.slice!(1..)
out << text
word = "漢字かな漢字"
out << word.slice!("かな") << word.slice!("ない") << word.slice!(/(漢)(字)/, 2) << word
line = "ab\ncd"
3.times { out << line.slice!(/./m) }
out << $~[0] << line.slice!(10) << line.slice!(/z/) << line
out
