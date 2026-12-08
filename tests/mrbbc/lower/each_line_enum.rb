s = "alpha\nbeta\ngamma"
[s.each_line.any? { |l| l.start_with?("bet") }, s.each_line.all? { |l| l.size >= 5 }, s.each_line.select { |l| l.include?("a") }, s.each_line.map(&:size), s.each_line.to_a, "".each_line.to_a]
