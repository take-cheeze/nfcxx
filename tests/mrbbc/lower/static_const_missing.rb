# const_missing of the program answers a read no scope has; a constant defined later is read as defined.
class Object
  def self.const_missing(name) = :"missing_#{name}"
end
def read_a = AA
$r = [read_a]
AA = 5
$r << read_a
$r << NoSuchThing
$r
