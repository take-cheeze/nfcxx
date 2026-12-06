# catch and throw (CRuby's run: the pinned mruby has no catch): a tag or none, the thrown value, a throw from nested
# methods and blocks, ensure clauses on the way, rescue clauses that do not take a throw, nested catches, and
# UncaughtThrowError (an ArgumentError) for a tag no catch has
def deep(n)
  n == 0 ? throw(:out, :bottom) : deep(n - 1)
end
r = []
r << catch(:a) { 1 }
r << catch(:a) { throw :a }
r << catch(:a) { throw :a, 5; 2 }
r << catch { |t| throw t, 7 }
r << catch(:out) { deep(5) }
r << catch(:o) { [1, 2, 3].each { |x| throw :o, x * 10 if x == 2 }; :none }
log = []
v = catch(:o) do
  begin
    throw :o, 1
  rescue Exception => e
    log << [:rescued, e]
  ensure
    log << :ensure
  end
  :after
end
r << v << log
begin
  throw :zz
rescue ArgumentError => e
  r << e.class << e.message
end
begin
  throw "s", 3
rescue UncaughtThrowError => e
  r << e.message
end
r << catch(:a) { catch(:b) { throw :a, 1 }; 2 }
r << catch(:a) { catch(:b) { throw :b, 1 } + 10 }
s = "str"
r << catch(s) { throw s, :same }
r << (catch("x") { throw "x", 1 } rescue $!.class)
def finder(list)
  catch(:found) do
    list.each { |x| list.each { |y| throw :found, [x, y] if x + y == 7 } }
    nil
  end
end
r << finder([1, 2, 5, 9]) << finder([1])
r << [1, 2].map { |x| catch(:skip) { throw :skip, -x if x == 1; x } }
i = 0
r << catch(:c) { break i + 100 }
r << loop { i += 1; catch(:c) { throw :c }; break i * 100 if i == 3 }
r << catch(:a) { 5.times { |k| break k * 2 if k == 2 }; }
r
