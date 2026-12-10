-- The variable names in the errors of safe navigation and of compound assignment.
local function clamp(x) return x < 0 ? 0 : x > 10 ? 10 : x end
local function dflt(t) return t?.v ?? -1 end
local function odd_sum(n) local s = 0 for i = 1, n do if i % 2 == 0 then continue end s += i end return s end
local acc = 0
for i = -20, 20 do acc += clamp(i) + dflt(i % 3 == 0 ? {v = i} : nil) + odd_sum(i % 5) end
print(acc)
local t = nil
local ok, err = pcall(function() local q = {} ; return q.a.b?.c end)
print(ok, err)
ok, err = pcall(function() local q = 5 ; return q?.x end)
print(ok, err)
ok, err = pcall(function() local q = {} ; q.a.b += 1 end)
print(ok, err)
ok, err = pcall(function() local q = {a = {}} ; q.a.b += 1 end)
print(ok, err)
ok, err = pcall(function() local q = {a = {}} ; local k = "zz"; q.a[k] += 1 end)
print(ok, err)
ok, err = pcall(function() gg_undefined += 1 end)
print(ok, err)
ok, err = pcall(function() local q = {}; q:nomethod?.() ; return "fine" end)
print(ok, err)
ok, err = pcall(function() local q = {m = 3}; q:m?.() end)
print(ok, err)
