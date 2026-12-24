# Integer#digits, fdiv and pow
def caught
  yield
rescue StandardError => e
  [e.class.name, e.message]
end
[
  0.digits, 1234.digits, 1234.digits(100), 255.digits(16), (2**70).digits.size, [12, 345].map(&:digits),
  caught { -1.digits }, caught { 1.digits(1) }, caught { 1.digits(-2) }, caught { 1.digits("a") },
  7.fdiv(2), 1.fdiv(0), 1.5.fdiv(2), (2**70).fdiv(2**69), [100, 5].inject(:fdiv), [2, 3].inject(:pow),
  2.pow(10), 3.pow(200, 1000007), (-3).pow(3, 7), 3.pow(3, -7), 2.pow(0, 1), 2.pow(2**65, 1000), (2**70).pow(3, 2**65 + 1),
  caught { 2.pow(-1, 5) }, caught { 2.pow(2, 0) }, caught { 2.pow(2, 1.5) }, caught { 2.pow(1.5, 3) }
]
