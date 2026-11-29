a = [1].freeze
h = { a: 2 }.freeze
s = "yes".freeze
i = 0
while i < 100
  ["temporary" + " allocation", [i], { i => i }]
  i += 1
end
[a.frozen?, h.frozen?, s.frozen?, a, h, s]
