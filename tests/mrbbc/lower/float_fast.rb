# Float with Float and with Integer through the runtime's fast path, and Float literals made once per site
def step(z, c) = z * z - 0.25 + c
r = []
z = 0.0
i = 0
while i < 2000
  z = step(z, 0.125)
  z = 0.0 if z > 1.0e6
  i += 1
end
r << (z * 1.0e6).round
a = 1.5
b = 3
r << a + b << a - b << a * b << a / b << b + a << b - a << b * a << b / a
r << (a < b) << (a <= 1.5) << (a > b) << (a >= 1.5) << (a == 1.5) << (a != 1.5) << (a == 1) << (2.0 == 2)
n = 0.0 / 0.0
m = 0.0 / 0.0
r << (n == n) << (n < 1.0) << (n != n) << (n == m) << (n == 1) << (1.0 / 0.0) << (-1.0 / 0.0) << (1.0 / 0)
r << -0.0 * 1.0
lits = []
3.times { lits << 2.5 }
r << lits << lits[0].equal?(lits[1]) << lits[0] + lits[1]
h = { 2.5 => :x }
r << h[lits[2]] << [1.0, 2.0].include?(2.0) << 1.5.frozen?
r
