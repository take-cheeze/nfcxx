class CustomMapBang
  def map!
    yield 4
  end
end
def map_return
  [1, 2].map! { |item| return "returned" if item == 2; item }
  "unreachable"
end
values = [1, 2]
other = values
mapped = values.map! { |item| item * 3 }
mapped[0] = 9
stopped = [1, 2, 3].map! { |item| break "stopped" if item == 2; item }
result = [values, other, mapped, [].map! { true }, [nil, false, 1].map!(&:to_s), map_return, stopped, CustomMapBang.new.map! { |item| item + 1 }]
result
