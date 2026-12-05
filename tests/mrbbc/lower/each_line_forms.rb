# String#each_line with a block: lines keep their "\n", a separator String, a nil separator (the whole String), and the
# receiver as the value
r = []
s = "alpha\nbeta\n\ngamma"
out = []
r << s.each_line { |line| out << line } << out
out = []
"one\ntwo\n".each_line { |line| out << line.size }
r << out
out = []
"axbxxc".each_line("x") { |line| out << line }
r << out
out = []
"a--b--".each_line("--") { |line| out << line }
r << out
out = []
"a\nb".each_line(nil) { |line| out << line }
r << out
out = []
"".each_line { |line| out << line }
r << out
first = "p\nq\n".each_line { |line| break line }
r << first
t = "m\nn\n"
out = []
t.each_line { |line| t << "z" if line == "m\n"; out << line }
r << out
r
