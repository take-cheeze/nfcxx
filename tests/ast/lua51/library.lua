-- 5.1's functions, names, escapes and the `arg` table (State::lua51).
print(_VERSION, unpack({ 1, 2, 3 }))
print(unpack({ 1, 2, 3 }, 2), (unpack({ 1, 2, 3 }, 2, 3)))
print(loadstring("return 1 + 1")(), loadstring("return ...")(5), loadstring("x x") == nil, (select(2, loadstring("x =", "=name")):match("^name:1:")))
print(table.getn({ 5, 6 }), table.maxn({ 1, 2, [10] = 1, [12.5] = 1, x = 1 }), table.maxn({}))
print(table.foreachi({ "a", "b" }, function(i, v) if v == "b" then return i .. v end end))
print(table.foreach({ k = "v" }, function(k, v) return k .. "=" .. v end), table.foreach({}, print))
for w in string.gfind("one two", "%a+") do print(w) end
local function f(...) return arg.n, arg[1], arg[2] end
print(f(), f(7), f(7, nil, 9))
local function g(a, ...) arg[1] = "set" arg.n = nil return a, arg[1], arg.n, #arg end
print(g(1, 2, 3))
local function h(...) arg = 5 return arg end
print(h(1))
local function k(...) local function inner() return arg[2] end return inner() end
print(k("p", "q"))
print((function(...) return select("#", ...) end)(nil, nil))
local goto = 3
local t = { goto = 4 }
print(goto, t.goto)
print("\q\/\%\-", '\65\066', "a\z  b", "\x41", "a\
b", "tab\tq\"")
print(("a.b"):gsub("%.", "%-"), ("x"):gsub("x", "%%"))
local r = { 1, 2, 3 }
print(table.remove(r, 7), table.remove(r, 0), table.remove({}), #r, table.remove(r, 1), r[1])
table.insert(r, 1, "f") table.insert(r, "l")
print(table.concat(r, ","))
local s = { 1 }
table.insert(s, 4, "far")
print(s[1], s[2], s[4])
print((pcall(unpack)), (pcall(table.getn, 1)))
print(pcall(function() return 1 + {} end))
