class Data
  def as_j = to_h
end
module Zd
  class Data
    def self.define(x) = "zd#{x}"
  end
  V = Data.define(3)
end
module Tz
  module Data
    VERSION = 1
  end
  include Data
end
module Ck
  class Loc
    A = Data.define(:count, :box)
    B = Data.define(:index) do
      def two = index * 2
    end
  end
end
p Zd::V, Ck::Loc::A.new(count: 1, box: 2).as_j, Ck::Loc::B.new(index: 4).two, Tz::VERSION
class Sc
  def self.define(*names, &blk) = [names, blk && blk.call]
end
X = Sc.define(:a, :b)
Y = Sc.define(:c) { 5 }
p X, Y
begin
  Integer.define(:x)
rescue NoMethodError => e
  puts "no define"
end
