class Tail
  def last
    :custom
  end
end
item = [7]
source = [1, item].freeze
result = [ [].last, [nil].last, [false].last, [0].last, source.last.equal?(item), source.length,
           [[], [false], [1, 2]].map(&:last), Tail.new.last ]
item << 8
result << source.last
result
