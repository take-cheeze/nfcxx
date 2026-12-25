e = [3, 4, 5].lazy.map { |x| puts x; x * 2 }
p e.next, e.next
p e.peek
p e.next
begin; e.next; rescue StopIteration => x; p x.class; end
p [1,2].lazy.map { |x| x == 2 ? x : nil }.next
e.rewind
p e.next
p [3,4,nil].lazy.map { |x| next if x.nil?; [x].lazy.find { |y| y == 4 } }.first(2)
