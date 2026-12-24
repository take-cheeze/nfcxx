# --closed-native, the members the runtime makes anew at each read (Float::INFINITY is a heap value, File::SEPARATOR a String):
# the slot that holds the one read at the start keeps it alive through the collections, as no constant list has it
# (the constant cache does, until the next definition of a method: Later)
def bounds(neg)
  neg ? -Float::INFINITY : Float::INFINITY
end

def sep
  File::SEPARATOR
end

bounds(true)
class Later
  def late = 1
end

GC.start
floats = []
strs = []
2000.times do |i|
  floats << (i + 1) * 1.0e-310
  strs << "s#{i}"
end
GC.start
more = []
2000.times { |i| more << (i + 1) * 3.0e-310 << "t#{i}" }
[bounds(false), bounds(true), bounds(false).class, sep, floats.length + strs.length + more.length]
