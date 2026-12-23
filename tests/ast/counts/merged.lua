-- A merged count run (NFCAST_COUNT_LINES and NFCAST_JIT_COUNT together, tests/ast/counts/merged.py, docs/notes/ast.md, "Counts per
-- line"): every way the machine code leaves a part of a loop to the interpreter, after accesses it has made itself. A table value
-- is 16 bytes. Every loop runs 1000 iterations.
function twice(x) return x * 2 end
function half(x) if x == 500 then return 0.5 end return x end   -- once a float where the code expects an integer
local a, b, c, d, e = {}, {}, {}, {}, {}
for i = 1, 1000 do a[i] = i; b[i] = i; c[i] = 0; d[i] = i end
d[300] = nil
b[700] = 1.5
local n = 0
for i = 1, 1000 do
  c[i] = a[i] + b[i]                            -- reads a[i], then b[700] is a float: the statement is the interpreter's
  c[i] = d[i]                                   -- d[300] is nil: the copy reads it, then leaves
end
for i = 1, 1000 do
  if a[i] + half(i) > 0 then n = n + 1 end      -- the call returns a float once: a[i] was read before it
end
for i = 1, 1000 do
  if a[i] > 1000 then
    n = n + 1
  elseif a[i] + twice(i) > 0 then              -- a call in the second condition, after the first one's read
    n = n + 1
  end
end
for i = 1, 1000 do
  if (i % 2 == 0 ? a[i] : d[i]) > 0 then n = n + 1 end   -- arms of one size: d[300] is nil, the condition is the interpreter's
end
for i = 1, 1000 do
  e[i] = a[i]                                   -- the array grows: each store is the interpreter's, a[i] read before it
end
for i = 1, 1000 do
  if (i % 2 == 0 ? a[i] + a[i] : i) > b[i] then n = n + 1 end   -- arms of two sizes, then a read: a merged run keeps this one
end
for i = 1, 1000 do
  if a[i] > 0 and b[i] > 0 and twice(i) > 0 then n = n + 1 end  -- a read that may not run, then a call: and this one
end
print(n, c[700], e[1000])
