-- Records with named fields in loops (docs/notes/ast.md, "Fields"): particles made by a constructor with keys, an update loop
-- that reads and writes their fields through a local, and a loop over one record that is a local outside the loop.
local N = 200000
local ps = {}
for i = 1, N do ps[i] = {x = i * 1.0, y = 0.0, vx = 0.5, vy = i * 0.001} end
local dt = 0.01
for step = 1, 20 do
  for i = 1, N do
    local p = ps[i]
    p.x = p.x + p.vx * dt
    p.y = p.y + p.vy * dt
    if p.y > 1.0 then p.vy = -p.vy end
  end
end
local acc = {sx = 0.0, sy = 0.0, n = 0}
for i = 1, N do
  local p = ps[i]
  acc.sx = acc.sx + p.x
  acc.sy = acc.sy + p.y
  acc.n = acc.n + 1
end
print(acc.sx, acc.sy, acc.n)
