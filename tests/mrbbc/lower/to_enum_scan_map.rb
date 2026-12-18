# recv.to_enum(:m, args).map { } and .each { } of a String's scan (the block runs per match with $~ set; Regexp.last_match.dup
# keeps the match) and of a program method that yields one value or several; each answers the method's value.
class Cnt
  def pairs(n)
    n.times { |i| yield i, i * i }
    :done
  end
end
s = "ab12 cd345 ef6"
m = s.to_enum(:scan, /[a-z]+(\d+)/).map { Regexp.last_match.dup }
seen = []
each_value = s.to_enum(:scan, /[a-z]+/).each { |w| seen << [w, $~.end(0)] }
r = [m.size, m.map { |x| x[0] }, m.map { |x| x.begin(0) }, m.map { |x| x[1] }, s.to_enum(:scan, /\d+/).map { |d| d.to_i * 2 },
     seen, each_value, Cnt.new.to_enum(:pairs, 3).map { |a, b| a + b }, Cnt.new.to_enum(:pairs, 2).each { |a, b| },
     "x".to_enum(:scan, /y/).map { 1 }]
r
