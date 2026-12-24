# CORE_FIRST of <<, getbyte and clear, which the program defines on its own classes: a String, an Array or an Integer runs the
# builtin with no lookup, a program object its method. A class's own `def self.push` is on no core value either.
class Out
  def initialize = @log = []
  def <<(v)
    @log << v
    self
  end
  def getbyte(i) = "byte #{i}"
  def clear = @log.clear
  def log = @log
end
class Report
  def self.push(v) = "pushed #{v}"
  def push(v) = "push #{v}"
end
module Shift
  def self.of(a, b) = a << b
  def self.byte(s, i) = s.getbyte(i)
  def self.wipe(x) = x.clear
end
o = Out.new
s = "ab"
a = [1]
r = [Shift.of(1, 4), Shift.of(-3, 2), Shift.of(5, 0), Shift.of(256, -4), Shift.of(1, 40), Shift.of(s, "cd"), Shift.of(a, 9),
     Shift.of(o, 7).log]
Shift.of(1 << 20, 50).then { |big| r << (big == 1 << 70) << (big >> 60) }
r << Shift.byte("abc", 0) << Shift.byte("abc", -1) << Shift.byte("abc", 3) << Shift.byte("abc", -4) << Shift.byte("\xff\x00", 1)
r << Shift.byte("\xff", 0) << Shift.byte("", 0) << Shift.byte(o, 5)
r << Shift.wipe([1, 2]) << Shift.wipe({ a: 1 }) << Shift.wipe(o)
r << Report.push(1) << Report.new.push(2) << a.push(3)
r << (begin; Shift.of("x".freeze, "y"); rescue => e; e.class; end) << (begin; Shift.of([].freeze, 1); rescue => e; e.class; end)
r << (begin; Shift.of(nil, 1); rescue => e; e.class; end) << (begin; Shift.byte([1], 0); rescue => e; e.class; end)
r
