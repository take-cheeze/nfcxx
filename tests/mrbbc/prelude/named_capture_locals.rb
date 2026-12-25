# named captures as locals (/(?<x>..)/ =~ s), and as MatchData#inspect names them
def f(field)
  if field == "x"
    1
  elsif /\A(?<table>(?:\w+\.)?\w+)\.(?<column>\w+)\z/ =~ field
    [table, column]
  elsif block_given?
    yield field
  end
end
def g(s)
  a = b = 0
  return [$~, a, b] if /(?<a>.)(?<b>.)?/ =~ s
  [a, b]
end
def h(s) = [1].map { |_| /(?<q>\d)/ =~ s ? q : q.inspect }
p f("a.b"), f("a.b.c"), f("zz") { |x| x }, g("mn"), g(""), h("4"), h("z")
def k(s)
  x = 5
  n = (/(?<x>\d+)-(?<y>\w+)?/ =~ s and [x.to_i, y])
  [n, x, y, (/(?<x>zz)/ =~ s), x]
end
p k("a12-b"), k("q"), k("1-")
p(/(?<yy>\d+)-(?<m>x)?/.match("12-"), /(.)(.)/.match("ab"))
