-- Known bytes per line for the JIT's counters and the count build's lines (tests/ast/counts/lines.py jit and jitsame,
-- docs/notes/ast.md, "JIT counts"), a table value being 16 bytes. Every loop runs 1000 iterations.
function id(x) return x end
local a, b, c, d, z = {}, {}, {}, {}, {}
for i = 1, 1000 do c[i] = 0; d[i] = true; z[i] = i end
d[500] = nil                                    -- a condition reads a nil: the machine code leaves it to the interpreter
z[501] = 1.5                                    -- not an integer: so is this read
for i = 1, 1000 do
  a[i] = i                                      -- the array grows: the interpreter does the store
end
for i = 1, 1000 do
  b[i] = a[i]
  c[i] = a[i] + b[i]
end
local n, k = 0, 1
while k <= 1000 do
  if a[k] > 50 and b[k] then n = n + 1 end      -- b[k] is read when a[k] > 50
  if d[k] then n = n + 1 end
  k = k + 1
end
for i = 1, 1000 do
  if (i % 2 == 0 ? a[i] + a[i] : z[i]) > 0 then n = n + 1 end  -- one arm reads two elements, the other one
end
for i = 1, 1000 do
  n = n + id(i)                                 -- a call of a global reads it
end
print(n, a[1000], c[1000])
