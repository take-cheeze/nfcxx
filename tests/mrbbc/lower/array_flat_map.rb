class CustomFlatMap
  def flat_map
    yield 4
  end
end
def flat_map_return
  [1, 2].flat_map { |item| return "returned" if item == 2; true }
  "unreachable"
end
values = [1]
selected = values.flat_map { |item| values << 2 if item == 1; item == 2 }
stopped = [1, 2].flat_map { |item| break "stopped" if item == 2; true }
nested = [[1, [2]], [], [3]].flat_map { |item| item }
result = [nested, [1, 2].flat_map { |item| [item, item + 10] }, [1, 2, 3].flat_map { |item| item > 1 }, [nil, false, 0, ""].flat_map { |item| item }, [].flat_map { true }, [1, 2].freeze.flat_map { true }, [nil, false, 1].flat_map(&:nil?), values, selected, stopped, flat_map_return, CustomFlatMap.new.flat_map { |item| item + 1 }]
result
