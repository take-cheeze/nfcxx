class CustomFilter
  def filter
    yield 4
  end
end
def filtering_return
  [1, 2].filter { |item| return "returned" if item == 2; true }
  "unreachable"
end
values = [1]
selected = values.filter { |item| values << 2 if item == 1; item == 2 }
stopped = [1, 2].filter { |item| break "stopped" if item == 2; true }
result = [[1, 2, 3].filter { |item| item > 1 }, [nil, false, 0, ""].filter { |item| item }, [].filter { true }, [1, 2].freeze.filter { true }, [nil, false, 1].filter(&:nil?), values, selected, stopped, filtering_return, CustomFilter.new.filter { |item| item + 1 }]
result
