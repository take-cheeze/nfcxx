# self calls of core class names the program does not define: Class#superclass and ancestors in a module's method, wday
# of a Time, and the input record separator
module Reflect
  def sup; superclass; end
  def anc; ancestors.first; end
end
class A; end
class B < A; extend Reflect; end
module DayOf
  def day_of; wday; end
end
class Time; include DayOf; end
[B.sup, B.anc, Time.at(0).utc.day_of, $/]
