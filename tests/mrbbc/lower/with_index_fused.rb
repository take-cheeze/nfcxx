# a blockless map, each, select, reject, filter_map or flat_map with with_index(offset) or each_with_index and a block: one loop (the blockless call's Enumerator is fused away)
xs = [10, 20, 30]
r = []
r << xs.map.with_index { |x, i| x + i }
r << xs.map.with_index(1) { |x, i| [x, i] }
r << xs.map.each_with_index { |x, i| x * i }
acc = []
r << xs.each.with_index(5) { |x, i| acc << i } << acc
r << xs.select.with_index { |x, i| i.even? }
r << xs.reject.with_index { |x, i| i == 1 }
r << xs.filter_map.with_index { |x, i| x / 10 if i > 0 }
r << xs.flat_map.with_index { |x, i| [x] * i }
r << { a: 1, b: 2 }.map.with_index { |(k, v), i| "#{k}#{v}#{i}" }
r << (1..4).map.with_index(-1) { |x, i| x * i }
r << xs.each_with_index.map { |x, i| x - i }
table = [[:lda, 1], [:sta], [:jmp, 2, 3]]
code = [
  "case op",
  *table.map.with_index do |args, opcode|
    "when #{opcode} # #{args[0]} #{args.size}"
  end,
  "end"
]
r << code
r << xs.map.with_index { |x, i| break i * 100 if i == 1; x }
r
