# CHR_LOCAL: `c = s[i]` keeps the character's byte, and makes the String only where the local is needed as an object.
WS = " \t\n"
def scan(s)
  out = []
  i = 0
  n = s.size
  while i < n
    c = s[i]
    if c == "(" || c == ")"
      out << c
      i += 1
    elsif c != '"' && !WS.include?(c)
      j = i
      j += 1 while j < n && !WS.include?(s[j]) && s[j] != "(" && s[j] != ")"
      out << s[i...j]
      i = j > i ? j : i + 1
    else
      i += 1
    end
  end
  out
end
p scan("(add (mul a b) \"q\"\tcd)")
# one object, whichever way the paths meet
def same(s, i, twice)
  c = s[i]
  keep = nil
  keep = c if c == "a"
  return :other if c != "a" && twice
  d = c
  d << "!" if d
  [c, d, keep, c.equal?(d), keep.nil? || keep.equal?(c)]
end
p same("abc", 0, true), same("abc", 1, false), same("abc", 1, true)
# out of range, negative, and a jump on the local
def step(s, i)
  c = s[i]
  return :none unless c
  c == "z" ? :z : c
end
p step("xyz", 2), step("xyz", 1), step("xyz", 9), step("xyz", -1), step("", 0)
def count(s)
  i = 0
  n = 0
  while (c = s[i])
    n += 1 if c == "l"
    i += 1
  end
  n
end
p count("hello world")
def short(s, i)
  c = s[i]
  r = c && c == "q"
  t = c || "none"
  [r, t]
end
p short("q", 0), short("x", 0), short("x", 4)
# other receivers and indexes
def any(x, k)
  c = x[k]
  return "yes" if c == "y"
  c.inspect
end
p any(%w[y n], 0), any(%w[y n], 1), any({ 1 => "y", 2 => "w" }, 1), any({ 1 => "y", 2 => "w" }, 2), any({}, 3)
p any("xyz", 1), any("xyz", "yz"), any("xyz", 0..1), any("y", 0)
# case: the literals of `when`
def kind(s, i)
  c = s[i]
  case c
  when "(" then :open
  when ")", "]" then :close
  when "ab" then :two
  when "" then :empty
  when nil then :nil
  when "0".."9" then c.to_i
  when String then c.upcase
  end
end
p((0..7).map { |i| kind("(a]7)é", i).class }, kind("(", 0), kind("x)", 1), kind("7", 0), kind("q", 0), kind("", 0))
# the local set again, in a loop and by other instructions
def again(s)
  c = s[0]
  r = []
  3.times { r << 1 }
  c = "x" if c == "a"
  r << c
  c = 5
  r << c
  c = s[1]
  c, d = d, c
  r << c << d
  c = s[2]
  c += "+" unless c == "+"
  r << c
end
p again("abc"), again("+a+")
# the String is the one of the time it was read, and is not frozen or shared
def later(s)
  c = s[0]
  s.replace("zzz") if c == "a"
  c << "1" unless c == "b"
  e = s[0]
  [c, e == "z", e, s]
end
p later(+"abc"), later(+"cde")
def first(s)
  c = s[0]
  return 1 if c == "1"
  [c, c.frozen?, c.size]
end
p first("1a"), first("a1")
def lit(s, i)
  c = s[i]
  a = %w[a b c].include?(c)
  h = { "a" => 1 }[c]
  b = [10, 20][c == "a" ? 0 : 1]
  [a, h, b, "<#{c}>", c + "!", "b" == c]
end
p lit("ab", 0), lit("ab", 1)
def opt(s, i = 0, c = s[i])
  c = s[i + 1] if c == "-"
  c == "-" ? "dash" : c
end
p opt("-x"), opt("--"), opt("a"), opt("-")
def yielding(s)
  c = s[0]
  return if c == "n"
  yield c
end
p(yielding("ab") { |x| x * 2 }, yielding("nb") { |x| x * 2 })
def captured(s)
  c = s[0]
  f = -> { c }
  c == "a" ? f.call : c
end
p captured("abc"), captured("bcd")
def rescued(s)
  c = s[0]
  raise "bad" if c == "b"
  c
rescue RuntimeError => e
  [c, e.message]
end
p rescued("abc"), rescued("bcd")
# case: only literals (the copy of the local is a byte too), and the index itself
def op(s, i)
  c = s[i]
  n = 0
  r = case c
      when "+", "-" then :sign
      when "**" then :pow
      when nil then :none
      when :a, 1 then :other
      when "(" then c
      else c * 2
      end
  while n < 2
    n += 1
    case s[n]
    when "b" then r = [r, c]
    when "c", nil then n += 1
    end
  end
  r
end
p op("+b", 0), op("ab*", 0), op("(cb", 0), op("**", 2), op(["**", "b"], 0), op([:a, "c"], 0), op([1, nil], 0), op([nil], 0)
def tr(s, i)
  case s[i]
  when true then :true
  when "a" then :a
  end
end
p tr("ab", 0), tr("ab", 1), tr([true], 0)
