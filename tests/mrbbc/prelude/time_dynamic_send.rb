# a Time's methods called by a name and arguments known only at run time (TimeWithZone#method_missing)
class TWZ
  def initialize(t) = @t = t
  def time = @t
  def respond_to_missing?(s, p) = time.respond_to?(s, p)
  def method_missing(...)
    r = time.__send__(...)
    r.is_a?(Time) ? TWZ.new(r) : r
  end
end
t = Time.at(5, 250, :usec)
z = TWZ.new(t)
p z.tv_nsec, z.tv_sec, z.tv_usec, z.nsec, z.usec, z.subsec, z.gmtime.class, z.wday, z.monday?, z.dst?, z.gmtoff.class, z.to_r, z.to_a.size, z.min
p t.tv_nsec, t.tv_sec, t.tv_usec, t.respond_to?(:tv_nsec)
def f(t, n, ...) = t.__send__(n, ...)
def g(t, n) = t.__send__(n)
def h(...) = Time.at(3, 4000, :nsec).__send__(...)

p g(t, :nsec), g(t, :tv_nsec)
p f(t, :tv_nsec), f(t, :nsec), f(t, :year)
p h(:tv_nsec)

def f2(t, n, *a) = t.__send__(n, *a)

p((f2(t, :tv_nsec) rescue 1))
p((f(t, :nsec) rescue 2))
p((f(t, :year) rescue 3))
p((f2(t, :strftime, "%Y") rescue 4))
p((f2("abc", :upcase) rescue 5))
p f(t, :to_i), f(t, :to_f), f(t, :+, 5), f(t, :<=>, t), f2(t, :to_s).size, f(t, :getlocal, "+09:00").hour, f(t, :round, 1), f(t, :hash) == t.hash, f(t, :is_a?, Time), f(t, :frozen?)
