class CustomReject
  def reject
    yield 5
  end
end
def rejecting_return
  [1, 2, 3].reject { |item| return "returned" if item == 2; false }
  "unreachable"
end
values = [1]
selected = values.reject { |item| values << 2 if item == 1; item == 2 }
stopped = [1, 2, 3].reject { |item| break "stopped" if item == 2; false }
result = [[1, 2, 3].reject { |item| item == 2 }, [nil, false, 0, ""].reject { |item| item }, [].reject { true }, [1, 2].freeze.reject { false }, [nil, false, 1].reject(&:nil?), selected, values, stopped, rejecting_return, CustomReject.new.reject { |item| item + 1 }]
result
