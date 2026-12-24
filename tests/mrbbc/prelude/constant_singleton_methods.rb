# frozen_string_literal: false

# Singleton methods of a constant that holds an Array or a Hash (csv's NO_QUOTED_FIELDS), and [] of an Array's subclass
class Csv
  NQ = []
  def NQ.[](_i)
    false
  end
  NQ.freeze
  H = {}
  def H.zz(x) = [x, size]
  V = [1, 2]
  class << V
    def tot = sum
    def []=(i, v)
      super(i, v * 2)
    end
  end
end
p Csv::NQ[0], Csv::NQ[5], Csv::H.zz(1), [][0], Csv::NQ.size, Csv::NQ.frozen?, Csv::NQ == [], Csv::NQ.class
def lk(a) = a[3]
p lk(Csv::NQ), lk([1, 2, 3, 4])
Csv::V[0] = 4
p Csv::V, Csv::V.tot, Csv::V[0], Csv::V.map { |x| x + 1 }, [1, 2].respond_to?(:tot)
Csv::H[:k] = 1
p Csv::H, Csv::H[:k]

class NQ < Array
  def [](i) = false
end
def lk(a) = a[3]
N = NQ.new
p N[0], lk(N), lk([1, 2, 3, 4]), lk({3 => 5})
