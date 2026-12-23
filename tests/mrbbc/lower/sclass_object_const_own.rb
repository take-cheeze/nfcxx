# Constants in the `class << OBJ` body of an object made just before (tmpdir's RANDOM): the body's own, seen by its methods.
MAX = "outer"
module Tmp
  MAX = "module"
  RANDOM = Object.new
  class << RANDOM
    MAX = 36**2
    def next = MAX - 1
    def each_max = [1].map { MAX }
  end
  RANDOM.freeze
  def self.max = MAX
end
result = [Tmp::RANDOM.next, Tmp::RANDOM.each_max, Tmp.max, MAX]
result
