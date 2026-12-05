# detect and find_all with a block (find_all of a Hash is an Array of pairs), and Hash#transform_keys
h = {a: 1, b: 2, c: 3}
r = [[3, 4, 5].detect { |x| x.even? }, [1, 3].detect { |x| x > 5 }, h.detect { |k, v| v > 1 }]
r += [[1, 2, 3, 4].find_all { |x| x.odd? }, h.find_all { |k, v| v != 2 }, (1..6).find_all { |i| i % 3 == 0 }]
r += [h.transform_keys { |k| k.to_s }, h.transform_keys { |k| :same }, h.transform_keys(&:to_s), {}.transform_keys { |k| k }]
r
