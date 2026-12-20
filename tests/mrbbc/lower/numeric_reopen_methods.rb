# methods a program defines on Numeric are the Integer's and the Float's (ActiveSupport's core_ext/numeric/bytes.rb: `1.kilobyte`)
class Numeric
  KILOBYTE = 1024
  def kilobytes = self * KILOBYTE
  alias :kilobyte :kilobytes
end
[1.kilobyte, 2.kilobytes, 1.5.kilobytes, (2**70).kilobyte > 0, Rational(1, 2).kilobytes]
