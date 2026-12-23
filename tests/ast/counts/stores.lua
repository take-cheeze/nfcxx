-- The stores of assignments (stores.py): a global's, and those of one with several targets.
local t, a, b = {x = 0, y = 0, 0, 0}, 0, 0
X = 1
for i = 1, 10 do X = i end
function f() return 1 end
a, b = b, a
t.x, t.y = 1, 2
t[1], a, Y = 3, 4, 5
for i = 1, 10 do t[1], t[2] = i, i end
X, Y = Y, X
t.x, X = f()
print(X, Y, t.x, t.y, t[1], t[2], a, b)
