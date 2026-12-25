# A Symbol that Marshal.load makes may name a method that nothing else in the program names, whose definition a closed
# program may have left out: the send by it is refused, or finds the method (--sym-ids keeps the names of all of them);
# never a wrong method or a NoMethodError.
class Quiet
  def only_from_data = :found
end
def by_data(name)
  Quiet.new.send(name)
rescue NotImplementedError
  :refused
end
name = Marshal.load("\x04\x08:\x13" + "only" + "_from" + "_data")
[name.to_s.size, %i[found refused].include?(by_data(name))]
