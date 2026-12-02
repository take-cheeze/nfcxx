# to_h of pairs and with a block, the blockless each_with_index chain of select, map and to_h, and any? without a block.
a = [5, 6, 7]
idx = a.each_with_index.select { |t, _| t > 5 }.map { |_, i| i }
pairs = [[1, 2], [3, 4]].to_h
blocked = %w[x yy].to_h { |s| [s, s.length] }
[idx, pairs, blocked, [nil, false].any?, [nil, 1].any?, [].any?, { "k" => 1 }.any?]
