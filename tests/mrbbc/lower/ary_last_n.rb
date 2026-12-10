# Array#last(n): the last n elements, all of them past the length, none for 0; a negative count is an ArgumentError
a = [1, 2, 3, 4, 5]
neg = begin
  a.last(-1)
rescue ArgumentError => e
  e.class
end
[a.last(2), a.last(0), a.last(9), [].last(3), a.last(1), a.first(2), neg, "abc".bytes.last(2)]
