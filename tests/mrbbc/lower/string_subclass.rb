class Lit < String
  def shout
    upcase + "!"
  end

  def tag
    "<#{self}>"
  end
end

a = Lit.new("abc")
b = "abc"
r = []
r << a.class.to_s << a.is_a?(String) << a.is_a?(Lit) << (String === a) << (Lit === b) << a.instance_of?(String)
r << a.shout << a.tag << a.size << a.length << a.upcase.class.to_s << (a + "d").class.to_s
r << (a == b) << (b == a) << a.eql?(b) << (a.hash == b.hash) << a.inspect << a.to_s.class.to_s << "#{a}x"
h = { a => 1 }
r << h["abc"] << h[a]
r << a[1] << a[0, 2] << a.sub("b", "X") << a.gsub(/b/, "Y") << a.to_sym
r << Lit.superclass.to_s
r << (case a when String then :str else :other end)
c = a.dup
c << "def"
r << c.class.to_s << c << a << c.frozen? << a.freeze.frozen?
r << File.join(Lit.new("x"), "y") << format("%s-%s", a, a) << ("zabcz" =~ Regexp.new(a)) << a.start_with?("ab")
r << Lit.new.empty? << Lit.new.class.to_s << [Lit.new("b"), Lit.new("a")].sort.map(&:to_s)
r
