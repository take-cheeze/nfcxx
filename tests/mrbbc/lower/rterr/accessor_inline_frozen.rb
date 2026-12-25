class Pt
  def inspect
    "frozen"
  end

  attr_accessor :x
end
pt = Pt.new
3.times { |i| pt.x = i }
pt.freeze
pt.x = 9
