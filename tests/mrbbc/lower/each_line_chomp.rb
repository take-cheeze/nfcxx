# String#each_line with chomp: true, and the paragraph mode of an empty separator (CRuby's lines; the pinned mruby has no
# chomp keyword, and its paragraphs keep every newline of a run), and the ArgumentError of another keyword
r = []
out = []
"a\r\nb\nc".each_line(chomp: true) { |line| out << line }
r << out
out = []
"axbxxc".each_line("x", chomp: true) { |line| out << line }
r << out
out = []
"a\n\n\nb\n".each_line("") { |line| out << line }
r << out
out = []
"a\n\nb\n\n".each_line("", chomp: true) { |line| out << line }
r << out
out = []
"\n\nabc".each_line("") { |line| out << line }
r << out
out = []
"a\r\n\r\nb".each_line("") { |line| out << line }
r << out
out = []
"a\n".each_line(nil, chomp: true) { |line| out << line }
r << out
out = []
"k\nl\n".each_line(chomp: false) { |line| out << line }
r << out
r << (begin; "a".each_line(strip: 1) { |line| line }; rescue ArgumentError => e; e.message; end)
r
