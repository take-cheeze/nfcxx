-- The operators of compiled code at their edges (docs/notes/ast.md, "Tiering", "The IL written by the tier"): the arithmetic,
-- bitwise and comparison operators and the numeric `for`, over a grid of integers and floats, in kernels typed for integers, for
-- floats, for one of each, and for numbers whose kind only the run knows (elements of tables). The kernels are made by `load`, one
-- per group of operators and typing, with the operator chosen by the first argument, so that the case compiles some sixty units and
-- not a thousand. A line per operator and typing: how many calls, and a hash of their results.
local mini, maxi, huge = math.mininteger, math.maxinteger, math.huge
local nan = huge - huge
local mtype, fmt = math.type, string.format

-- (the floats a bitwise operator cannot take come last: a version that is abandoned too often is given up)
local ints = {0, 1, -1, 2, 3, 7, -7, 63, 64, 65, -63, -64, 2^53 | 0, (2^53 | 0) + 1, -(2^53 | 0) - 1, 2^62 | 0, maxi, mini}
local flts = {0.0, -0.0, 2.0, 3.0, -7.0, 64.0, 2^53, 2^53 + 2, -2^53, 2^62, -2^63, 0.5, -1.5, 2^63, 2^64, 1e300, -huge, nan}
local all = {}
for _, v in ipairs(ints) do all[#all + 1] = v end
for _, v in ipairs(flts) do all[#all + 1] = v end

local function rec(h, ok, v)
  local s
  if not ok then
    s = v:find("attempt to perform 'n", 1, true) and "div0" or v:find("integer representation", 1, true) and "norep" or
        v:find("step is zero", 1, true) and "step0" or "error: " .. v
  elseif v ~= v then s = "nan"
  elseif mtype(v) == "float" then s = fmt("%.17g", v)
  else s = tostring(v) end
  for i = 1, #s do h = (h * 31 + s:byte(i)) % 1000000007 end
  return h
end

-- a function of (op, PARAMS) that returns the value of the OP-th of EXPRS, in which A and B stand for the operands. An operand that
-- is an element of a table is read into a local first, on every call: a read that has not run yet is not compiled.
local function kernel(params, a, b, exprs)
  local src = {"return function(op, " .. params .. ")\n"}
  if a:find("[", 1, true) then src[#src + 1] = "  local x = " .. a .. "\n" a = "x" end
  if b:find("[", 1, true) then src[#src + 1] = "  local y = " .. b .. "\n" b = "y" end
  for i, e in ipairs(exprs) do
    e = e:gsub("A", a):gsub("B", b)
    src[#src + 1] = (i == #exprs and i > 1 and "  else" or (i == 1 and "  if" or "  elseif") .. " op == " .. i .. " then") .. " return " .. e .. "\n"
  end
  src[#src + 1] = "  end\nend"
  return assert(load(table.concat(src)))()
end

local function box(v) return {v} end

local arith = {"A + B", "A - B", "A * B", "A / B", "A // B", "A % B", "A ^ B", "-A", "(A + B) * A - B", "A // B + A % B"}
local bits = {"A & B", "A | B", "A ~ B", "A << B", "A >> B", "~A"}
local cmp = {"A < B", "A <= B", "A > B", "A >= B", "A == B", "A ~= B", "not (A < B)", "A < B and B <= A or A == B"}

-- the typings: the parameters, what A and B are, the values of each, and whether each goes in a table
local typings = {
  {"ii", "a, b", "a", "b", ints, ints}, {"if", "a, b", "a", "b", ints, flts}, {"fi", "a, b", "a", "b", flts, ints}, {"ff", "a, b", "a", "b", flts, flts},
  {"nn", "t, u", "t[1]", "u[1]", all, all, true, true},
  {"ni", "t, b", "t[1]", "b", all, ints, true}, {"nf", "t, b", "t[1]", "b", all, flts, true},
  {"in", "a, u", "a", "u[1]", ints, all, false, true}, {"fn", "a, u", "a", "u[1]", flts, all, false, true},
}

for _, group in ipairs({{"arith", arith}, {"bits", bits}, {"cmp", cmp}}) do
  for _, ty in ipairs(typings) do
    local f = kernel(ty[2], ty[3], ty[4], group[2])
    local hs, n = {}, 0
    for op = 1, #group[2] do hs[op] = 7 end
    for _, x in ipairs(ty[5]) do
      local ax = ty[7] and box(x) or x
      for _, y in ipairs(ty[6]) do
        local ay = ty[8] and box(y) or y
        for op = 1, #group[2] do hs[op] = rec(hs[op], pcall(f, op, ax, ay)) end
        n = n + 1
      end
    end
    for op = 1, #group[2] do print(group[1], ty[1], group[2][op], n, hs[op]) end
  end
end

-- an operand that is a constant: the divisions and shifts by one, the comparisons with an integer no double holds
local carith = {"A // 7", "A // -7", "A % 7", "A % -7", "A // 1", "A // -1", "A % -1", "A % 1", "A * 3 % 7", "A ^ 2", "A ^ 0.5", "7 // A",
                "A / 0", "A % 2.5", "A // 0.5", "A // 0", "A % 0", "7 % A"}
local cbits = {"A << 3", "A >> 3", "A << 63", "A << 64", "A >> 64", "A << -3", "A >> -64", "A & 0xff", "A | 1", "A ~ -1", "1 << A", "-1 >> A"}
local ccmp = {"A < 10", "A <= 10", "10 < A", "10 >= A", "A < 9007199254740993", "9007199254740993 <= A", "A == 9007199254740993",
              "A > -9007199254740993", "A < 0.5", "A >= 0.5", "A == 0", "A ~= 0.0", "A < 1e300", "A == 9223372036854775807",
              "A <= 9223372036854775807", "A >= -9223372036854775807 - 1"}
for _, group in ipairs({{"arith", carith}, {"bits", cbits}, {"cmp", ccmp}}) do
  for _, ty in ipairs({{"i", "a", "a", ints}, {"f", "a", "a", flts}, {"n", "t", "t[1]", all, true}}) do
    local f = kernel(ty[2], ty[3], "", group[2])
    for op = 1, #group[2] do
      local h, n = 7, 0
      for _, x in ipairs(ty[4]) do
        h = rec(h, pcall(f, op, ty[5] and box(x) or x))
        n = n + 1
      end
      print(group[1], ty[1], group[2][op], n, h)
    end
  end
end

-- numeric `for`: how often the body runs (at most five times) and what the loop variable was, for every start, limit and step
local li = {1, 0, -1, 3, maxi, maxi - 1, mini, mini + 1}
local lf = {0.5, 2.5, -2.5, 1.0, huge, -huge, nan, 2^63, -2^63, 1e300}
local lall = {}
for _, v in ipairs(li) do lall[#lall + 1] = v end
for _, v in ipairs(lf) do lall[#lall + 1] = v end
local function loops(header, params, lim)
  local count = assert(load("return function(" .. params .. ") local n = 0 for i = " .. header .. " do n = n + 1 if n >= 5 then break end end return n end"))()
  local sum = assert(load("return function(" .. params .. ") local n, s = 0, 0 for i = " .. header .. " do s = s + i n = n + 1 if n >= 5 then break end end return s end"))()
  return count, sum
end
local ltypings = {
  {"iii", "a, b, c", "a, b, c", li, li, li}, {"ifi", "a, b, c", "a, b, c", li, lf, li}, {"iif", "a, b, c", "a, b, c", li, li, lf},
  {"fii", "a, b, c", "a, b, c", lf, li, li}, {"fff", "a, b, c", "a, b, c", lf, lf, lf}, {"ini", "a, t, c", "a, t[1], c", li, lall, li, true},
  {"ii1", "a, b", "a, b", li, li}, {"if1", "a, b", "a, b", li, lf}, {"fi1", "a, b", "a, b", lf, li}, {"ff1", "a, b", "a, b", lf, lf},
  {"in1", "a, t", "a, t[1]", li, lall, nil, true},
  {"ii-1", "a, b", "a, b, -1", li, li}, {"if-1", "a, b", "a, b, -1", li, lf}, {"ii2", "a, b", "a, b, 2", li, li}, {"ii-3", "a, b", "a, b, -3", li, li},
  {"ii.5", "a, b", "a, b, 0.5", li, li}, {"ff-.5", "a, b", "a, b, -0.5", lf, lf}, {"ii0", "a, b", "a, b, 0", li, li},
}
for _, ty in ipairs(ltypings) do
  local count, sum = loops(ty[3], ty[2])
  local hc, hs, n = 7, 7, 0
  for _, a in ipairs(ty[4]) do
    for _, b in ipairs(ty[5]) do
      local ab = ty[7] and box(b) or b
      for _, c in ipairs(ty[6] or {0}) do
        hc = rec(hc, pcall(count, a, ab, c))
        hs = rec(hs, pcall(sum, a, ab, c))
        n = n + 1
      end
    end
  end
  print("for", ty[1], n, hc, hs)
end
