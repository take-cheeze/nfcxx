class Collection
  def drop(n)
    [:custom, n]
  end
  def select
    yield :custom
    :own
  end
end
item = [7]
a = [0, item, false, nil].freeze
copy = a.drop(1)
copy << :new
item << 8
selected = a.select { |x| x }
empty = [].freeze
truthy = [nil, false, 0, "", []].select { |x| x }
skipped = [1, 2, 3].select { |x| next false if x == 2; true }
broken = [1, 2].select { |x| break :stopped }
custom = []
value = Collection.new.select { |x| custom << x }
[a.drop(0).equal?(a), copy, copy[0].equal?(item), a, a.drop(4), a.drop(99), a.drop(9223372036854775807), a.drop(1.9), a.drop(-0.5), selected, selected.frozen?, empty.select { true }, truthy, skipped, broken, Collection.new.drop(2), custom, value]
