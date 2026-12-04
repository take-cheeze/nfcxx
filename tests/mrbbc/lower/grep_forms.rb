# Enumerable#grep and grep_v (=== of a Regexp, a Class, a Range, a value), with and without a block, of an Array, a Hash's pairs and a Range
words = ["apple", "banana", "cherry", "avocado"]
mixed = [1, "two", :three, 4.5, nil, [6], 7]
r = []
r << words.grep(/^a/)
r << words.grep_v(/^a/)
r << words.grep(/an/) { |w| w.upcase }
r << words.grep_v(/an/) { |w| w.size }
r << mixed.grep(Integer)
r << mixed.grep(String)
r << mixed.grep_v(Numeric)
r << [1, 5, 9, 12, 2.5, "x"].grep(2..9)
r << [1, 5, 9, 12].grep(2...9) { |x| x * 10 }
r << [:_adc, :lda, :_sbc, :sta].grep(/^_/)
r << [1, 2, 1, 3].grep(1)
r << { a: 1, b: 2 }.grep(Array)
r << (1..10).grep(3..5)
r << (1..6).grep_v(2..4) { |x| -x }
r << [].grep(Integer)
r << ["x1", "y2", "x3"].grep(/x(\d)/) { $1.to_i }
r
