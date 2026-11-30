class CustomFilterMap
  def filter_map
    yield 4
  end
end
def filter_map_return
  [1, 2].filter_map { |item| return "returned" if item == 2; true }
  "unreachable"
end
values = [1]
selected = values.filter_map { |item| values << 2 if item == 1; item == 2 }
stopped = [1, 2].filter_map { |item| break "stopped" if item == 2; true }
result = [[1, 2, 3].filter_map { |item| item > 1 }, [nil, false, 0, ""].filter_map { |item| item }, [].filter_map { true }, [1, 2].freeze.filter_map { true }, [nil, false, 1].filter_map(&:nil?), values, selected, stopped, filter_map_return, CustomFilterMap.new.filter_map { |item| item + 1 }]
result
