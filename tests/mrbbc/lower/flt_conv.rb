# FLT_CONV: to_i and truncate of an operator's result take the Float unboxed (mrbbc_flt_send0): no box for a value an
# Integer word holds; a larger one, NaN and the infinities go the boxed way. An operand that is no Float leaves the
# register a value, and the send is the ordinary one (an Integer's, a String's).
def f(a, b)
  (a * b).to_i
end

def g(a, b)
  (a + b).truncate
end

def h(a, b, c)
  ((a - b) / c).to_i & 63
end

def safe(a, b)
  f(a, b)
rescue FloatDomainError => e
  e.class
end

r = []
r << f(1.5, 2.0) << f(-2.5, 3.0) << f(3, 4) << f(0.1, 0.2) << f(-0.0, 1.0)
r << g(1.9, 0.05) << g(-1.9, -0.05) << g(2, 3) << g(0.5, 0.49)
r << h(1000.75, 0.5, 2.0) << h(-1000.75, 0.5, 2.0) << h(7, 1, 2)
r << f(1.0e18, 3.0) << f(-1.0e18, 3.9) << f(1.0e19, 1.0e19) << g(-4.0e18, -4.0e18)
r << f("ab", 2)
zero = 0.0
[zero / zero, 1.0 / zero, -1.0 / zero].each { |v| r << safe(v, 1.0) }
x = 0
i = 0
while i < 1000
  x += (i * 0.37).to_i
  i += 1
end
r << x
r
