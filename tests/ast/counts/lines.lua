-- Known counts per line (tests/ast/counts/lines.py, docs/notes/ast.md, "Counts per line"): one statement to a line.
local function twice(x)
  return x + x
end
local function fact(k)
  if k <= 1 then return 1 end
  return k * fact(k - 1)
end
local s = 0
for i = 1, 3000 do
  s = s + twice(i)
end
local b = 0
for i = 1, 100 do
  for j = 1, i do
    b = b + 1
  end
end
print(s, b, fact(10))
