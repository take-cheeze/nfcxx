class CustomEachObject
  def each_with_object(memo)
    yield 9, memo
    memo
  end
end
def each_object_return
  [1, 2].each_with_object([]) { |item, memo| return "returned" if item == 2 }
  "unreachable"
end
memo = []
returned = [1, 2, 3].each_with_object(memo) { |item, object| object << item; "allocated".dup }
hash = [1, 2].each_with_object({}) { |item, object| object[item] = "v#{item}" }
growing = [1]
grown = growing.each_with_object([]) { |item, object| object << item; growing << 2 if item == 1 }
shrinking = [1, 2, 3]
shrunk = shrinking.each_with_object([]) { |item, object| object << item; shrinking.pop }
stopped = [1, 2].each_with_object([]) { |item, object| break "stopped" if item == 2; object << item }
frozen = [].freeze
frozen_result = [1].freeze.each_with_object(frozen) { |item, object| "allocated".dup }
result = [memo, returned.equal?(memo), [hash[1], hash[2]], grown, shrunk, stopped, each_object_return, frozen_result.equal?(frozen), frozen_result.frozen?, [].each_with_object(false) { 1 }, [1].each_with_object(nil) { |item, object| object }, [1].each_with_object(0) { |item, object| 99 }, [1].each_with_object([]) { |item, object| object = [item] }, CustomEachObject.new.each_with_object([]) { |item, object| object << item }]
result
